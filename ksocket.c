/*
==============================
Group Details:
Member 1 Name: Sharanya Baidya
Member 1 Roll number: 23CS30064
Member 2 Name: Raktim Kundu
Member 2 Roll number: 23CS30044
================================
*/

#include "ksocket.h"

// Global variable definitions (owned here; initksocket.c gets them via extern)
SharedMemory   *SM          = NULL;
NET_SOCKET     *net_sockets = NULL;
struct sembuf   sem_decrement, sem_increment;
int semid_shared_mem = -1;
int semid_net_socket = -1;
int shmid_shared_mem = -1;
int shmid_net_socket = -1;
int semid_init       = -1;
int semid_ktp        = -1;

// Initialise global sembuf structs used by P/V macros
void init_sembuf(void) {
    sem_decrement.sem_num = 0;
    sem_decrement.sem_op  = -1;
    sem_decrement.sem_flg = 0;
    sem_increment.sem_num = 0;
    sem_increment.sem_op  =  1;
    sem_increment.sem_flg = 0;
}

// Attach to shared memory and semaphores created by initksocket
static void retrieve_SHARED_MEMORY(void) {
    if (SM != NULL && net_sockets != NULL)
        return;

    key_t keys[6];
    keys[0] = ftok(IPC_PATH, KEY_A);
    keys[1] = ftok(IPC_PATH, KEY_B);
    keys[2] = ftok(IPC_PATH, KEY_C);
    keys[3] = ftok(IPC_PATH, KEY_D);
    keys[4] = ftok(IPC_PATH, KEY_E);
    keys[5] = ftok(IPC_PATH, KEY_F);

    shmid_net_socket = shmget(keys[0], sizeof(NET_SOCKET),        0666);
    semid_net_socket = semget(keys[1], 1,                         0666);
    shmid_shared_mem = shmget(keys[2], sizeof(SharedMemory) * N,  0666);
    semid_shared_mem = semget(keys[3], 1,                         0666);
    semid_init       = semget(keys[4], 1,                         0666);
    semid_ktp        = semget(keys[5], 1,                         0666);

    if (shmid_net_socket < 0 || semid_net_socket < 0 ||
        shmid_shared_mem < 0 || semid_shared_mem < 0 ||
        semid_init < 0 || semid_ktp < 0) {
        fprintf(stderr, "KTP: initksocket not running. Please start it first.\n");
        exit(EXIT_FAILURE);
    }

    net_sockets = (NET_SOCKET   *)shmat(shmid_net_socket, NULL, 0);
    SM          = (SharedMemory *)shmat(shmid_shared_mem, NULL, 0);

    if (net_sockets == (void *)-1 || SM == (void *)-1) {
        perror("retrieve_SHARED_MEMORY: shmat");
        exit(EXIT_FAILURE);
    }
}

static int find_free_socket_slot(void) {
    for (int i = 0; i < N; i++)
        if (SM[i].sock_info.free) return i;
    return -1;
}

static int find_process_socket(void) {
    pid_t pid = getpid();
    for (int i = 0; i < N; i++)
        if (!SM[i].sock_info.free && SM[i].sock_info.pid == pid)
            return i;
    return -1;
}

static void init_windows(int i) {
    for (int s = 0; s < MAX_SEQ_NUM; s++) {
        SM[i].swnd.slots[s]          = -1;
        SM[i].send_info.timestamps[s] = -1;
        SM[i].rwnd.slots[s] = (s < BUFFER_SIZE) ? s : -1;
    }
    SM[i].swnd.size  = BUFFER_SIZE;
    SM[i].rwnd.size  = BUFFER_SIZE;
    SM[i].swnd.start = 0;
    SM[i].rwnd.start = 0;
    SM[i].send_info.free_slots = BUFFER_SIZE;
    SM[i].recv_info.base_idx   = 0;
    SM[i].buffer_full          = 0;
    for (int b = 0; b < BUFFER_SIZE; b++) {
        SM[i].recv_info.active[b]  = 0;
        SM[i].recv_info.lengths[b] = 0;
        SM[i].send_info.lengths[b] = 0;
    }
}

static int find_free_buffer_slot(int sockfd) {
    for (int b = 0; b < BUFFER_SIZE; b++) {
        int occupied = 0;
        for (int s = 0; s < MAX_SEQ_NUM; s++) {
            if (SM[sockfd].swnd.slots[s] == b) { occupied = 1; break; }
        }
        if (!occupied) return b;
    }
    return -1;
}

static int check_destination_match(int sockfd, const char *dest_ip, uint16_t dest_port) {
    return (strcmp(SM[sockfd].sock_info.dest_ip, dest_ip) == 0 &&
            SM[sockfd].sock_info.dest_port == dest_port);
}

int k_socket(int domain, int type, int protocol) {
    retrieve_SHARED_MEMORY();
    init_sembuf();

    if (type != SOCK_KTP) {
        errno = EINVAL;
        return -1;
    }

    // Hold lock for the entire find+claim sequence to avoid race condition
    P(semid_shared_mem);
    int slot = find_free_socket_slot();
    if (slot < 0) {
        V(semid_shared_mem);
        errno = ENOSPACE;
        return -1;
    }
    SM[slot].sock_info.free = 0;
    SM[slot].sock_info.pid  = getpid();
    V(semid_shared_mem);

    // Ask initksocket to open a UDP socket
    // Signal: sock_id=0 and ip_addr empty means "create socket"
    P(semid_net_socket);
    memset(net_sockets, 0, sizeof(NET_SOCKET));
    V(semid_net_socket);

    V(semid_init);
    P(semid_ktp);

    P(semid_net_socket);
    if (net_sockets->sock_id < 0) {
        errno = net_sockets->err_code;
        P(semid_shared_mem);
        SM[slot].sock_info.free = 1;
        V(semid_shared_mem);
        V(semid_net_socket);
        return -1;
    }
    SM[slot].sock_info.udp_sockid = net_sockets->sock_id;
    memset(net_sockets, 0, sizeof(NET_SOCKET));
    V(semid_net_socket);

    P(semid_shared_mem);
    init_windows(slot);
    V(semid_shared_mem);

    srand((unsigned)(time(NULL) ^ getpid()));
    return slot;
}

int k_bind(char src_ip[], uint16_t src_port, char dest_ip[], uint16_t dest_port) {
    retrieve_SHARED_MEMORY();
    init_sembuf();

    P(semid_shared_mem);
    int slot = find_process_socket();
    if (slot < 0) {
        V(semid_shared_mem);
        errno = EINVAL;
        return -1;
    }
    V(semid_shared_mem);

    // Ask initksocket to bind the UDP socket to src_ip:src_port
    P(semid_net_socket);
    net_sockets->sock_id = SM[slot].sock_info.udp_sockid;
    strncpy(net_sockets->ip_addr, src_ip, INET_ADDRSTRLEN - 1);
    net_sockets->ip_addr[INET_ADDRSTRLEN - 1] = '\0';
    net_sockets->port = src_port;
    V(semid_net_socket);

    V(semid_init);
    P(semid_ktp);

    P(semid_net_socket);
    if (net_sockets->sock_id < 0) {
        errno = net_sockets->err_code;
        memset(net_sockets, 0, sizeof(NET_SOCKET));
        V(semid_net_socket);
        return -1;
    }
    memset(net_sockets, 0, sizeof(NET_SOCKET));
    V(semid_net_socket);

    // Store destination address for later validation in k_sendto
    P(semid_shared_mem);
    strncpy(SM[slot].sock_info.dest_ip, dest_ip, INET_ADDRSTRLEN - 1);
    SM[slot].sock_info.dest_ip[INET_ADDRSTRLEN - 1] = '\0';
    SM[slot].sock_info.dest_port = dest_port;
    V(semid_shared_mem);

    return 0;
}

ssize_t k_sendto(int sockfd, const void *buf, size_t len, int flags,
                 const struct sockaddr *dest_addr, socklen_t addrlen) {
    retrieve_SHARED_MEMORY();
    init_sembuf();

    if (sockfd < 0 || sockfd >= N) { errno = EINVAL; return -1; }

    P(semid_shared_mem);
    if (SM[sockfd].sock_info.free) {
        V(semid_shared_mem);
        errno = EINVAL;
        return -1;
    }
    V(semid_shared_mem);

    char dest_ip[INET_ADDRSTRLEN];
    const struct sockaddr_in *ai = (const struct sockaddr_in *)dest_addr;
    if (inet_ntop(AF_INET, &ai->sin_addr, dest_ip, INET_ADDRSTRLEN) == NULL) {
        errno = EINVAL; return -1;
    }
    uint16_t dest_port = ntohs(ai->sin_port);

    P(semid_shared_mem);

    if (!check_destination_match(sockfd, dest_ip, dest_port)) {
        V(semid_shared_mem); errno = ENOTBOUND; return -1;
    }
    // Reject if send buffer is full OR receiver's window is closed.
    // swnd.size==0 means the receiver advertised rwnd=0; we must wait
    // for a gratuitous ACK from thread R before sending more.
    if (SM[sockfd].send_info.free_slots <= 0 || SM[sockfd].swnd.size == 0) {
        V(semid_shared_mem); errno = ENOSPACE; return -1;
    }

    // Assign a seq number strictly inside the current window so that
    // thread S will transmit it on its next wake-up.
    int seq = -1;
    for (int k = 0; k < SM[sockfd].swnd.size; k++) {
        int s = (SM[sockfd].swnd.start + k) % MAX_SEQ_NUM;
        if (SM[sockfd].swnd.slots[s] == -1) { seq = s; break; }
    }
    if (seq == -1) {
        // All slots inside the window are already occupied
        V(semid_shared_mem); errno = ENOSPACE; return -1;
    }

    int buf_idx = find_free_buffer_slot(sockfd);
    if (buf_idx < 0) {
        V(semid_shared_mem); errno = ENOSPACE; return -1;
    }

    size_t copy_len = (len > MAX_MSG_SIZE) ? MAX_MSG_SIZE : len;
    memcpy(SM[sockfd].send_info.buffer[buf_idx], buf, copy_len);
    SM[sockfd].send_info.lengths[buf_idx]  = (int)copy_len;
    SM[sockfd].swnd.slots[seq]             = buf_idx;
    SM[sockfd].send_info.timestamps[seq]   = -1;
    SM[sockfd].send_info.free_slots--;

    V(semid_shared_mem);
    return (ssize_t)copy_len;
}

ssize_t k_recvfrom(int sockfd, void *buf, size_t len, int flags,
                   struct sockaddr *src_addr, socklen_t *addrlen) {
    retrieve_SHARED_MEMORY();
    init_sembuf();

    if (sockfd < 0 || sockfd >= N) { errno = EINVAL; return -1; }

    P(semid_shared_mem);

    if (SM[sockfd].sock_info.free) {
        V(semid_shared_mem); errno = EINVAL; return -1;
    }

    int base = SM[sockfd].recv_info.base_idx;
    if (!SM[sockfd].recv_info.active[base]) {
        V(semid_shared_mem); errno = ENOMESSAGE; return -1;
    }

    int data_len = SM[sockfd].recv_info.lengths[base];
    size_t copy_len = ((size_t)data_len < len) ? (size_t)data_len : len;
    memcpy(buf, SM[sockfd].recv_info.buffer[base], copy_len);

    SM[sockfd].recv_info.active[base]  = 0;
    SM[sockfd].recv_info.lengths[base] = 0;

    // Slide rwnd: reassign this buffer slot to the seq BUFFER_SIZE ahead
    for (int s = 0; s < MAX_SEQ_NUM; s++) {
        if (SM[sockfd].rwnd.slots[s] == base) {
            SM[sockfd].rwnd.slots[s] = -1;
            SM[sockfd].rwnd.slots[(s + BUFFER_SIZE) % MAX_SEQ_NUM] = base;
            break;
        }
    }

    SM[sockfd].recv_info.base_idx = (base + 1) % BUFFER_SIZE;
    if (SM[sockfd].rwnd.size < BUFFER_SIZE) SM[sockfd].rwnd.size++;

    // Was full, now has space: thread R will send a gratuitous ACK
    if (SM[sockfd].rwnd.size == 1)
        SM[sockfd].buffer_full = 1;

    if (src_addr && addrlen) {
        struct sockaddr_in *sa = (struct sockaddr_in *)src_addr;
        memset(sa, 0, sizeof(*sa));
        sa->sin_family = AF_INET;
        inet_pton(AF_INET, SM[sockfd].sock_info.dest_ip, &sa->sin_addr);
        sa->sin_port = htons(SM[sockfd].sock_info.dest_port);
        *addrlen = sizeof(struct sockaddr_in);
    }

    V(semid_shared_mem);
    return (ssize_t)copy_len;
}

int k_close(int sockfd) {
    retrieve_SHARED_MEMORY();
    init_sembuf();

    if (sockfd < 0 || sockfd >= N) { errno = EINVAL; return -1; }

    P(semid_shared_mem);
    if (SM[sockfd].sock_info.free) {
        V(semid_shared_mem); errno = EINVAL; return -1;
    }

    int udp_fd = SM[sockfd].sock_info.udp_sockid;
    memset(&SM[sockfd], 0, sizeof(SharedMemory));
    SM[sockfd].sock_info.free      = 1;
    SM[sockfd].sock_info.udp_sockid = udp_fd; // GC still needs this to close the fd

    V(semid_shared_mem);
    return 0;
}

int dropMessage(float prob) {
    float r = (float)rand() / ((float)RAND_MAX + 1.0f);
    return (r < prob) ? 1 : 0;
}