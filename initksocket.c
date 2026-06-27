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
#include <pthread.h>
#include <signal.h>

/* Per-socket timestamp of the last transmission burst.
   Kept outside SharedMemory because the window struct has no such field;
   only thread S reads/writes this, so no extra lock is needed beyond
   semid_shared_mem which thread S already holds. */
static time_t tx_time[N];

/* Thread handles – needed by sigHandler to cancel them on shutdown */
static pthread_t tid_receiver, tid_sender, tid_gc;

/* semctl union – required by POSIX on some Linux versions */
union semun { int val; struct semid_ds *buf; unsigned short *array; };

/* ------------------------------------------------------------------ */
/*  Forward declarations                                               */
/* ------------------------------------------------------------------ */
static void  setup_ipc(void);
static void  teardown_ipc(void);
static void  dispatch_gratuitous_acks(void);
static void  handle_data_pkt(int idx, uint8_t seq, const uint8_t *payload, int plen);
static void  handle_ack_pkt(int idx, uint8_t ack, uint8_t rwnd);
static void  transmit_pkt(int idx, uint8_t seq, int buf_slot);
static void  emit_ack(int idx, uint8_t ack_seq, uint8_t win);
static void *recv_thread(void *unused);
static void *send_thread(void *unused);
static void *gc_thread(void *unused);
static void  on_signal(int sig);

/*  main                                                               */
int main(void)
{
    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);

    srand((unsigned)(time(NULL) ^ getpid()));
    init_sembuf();   /* initialise sem_decrement / sem_increment */
    setup_ipc();
    atexit(teardown_ipc);

    if (pthread_create(&tid_receiver, NULL, recv_thread, NULL) != 0) {
        perror("[INIT] pthread_create recv"); exit(EXIT_FAILURE);
    }
    if (pthread_create(&tid_sender,   NULL, send_thread, NULL) != 0) {
        perror("[INIT] pthread_create send"); exit(EXIT_FAILURE);
    }
    if (pthread_create(&tid_gc,       NULL, gc_thread,   NULL) != 0) {
        perror("[INIT] pthread_create gc");   exit(EXIT_FAILURE);
    }
    pthread_detach(tid_receiver);
    pthread_detach(tid_sender);
    pthread_detach(tid_gc);

    printf("[INIT] Service started | pid=%d\n", getpid());

    /* ----------------------------------------------------------------
     * Main service loop – handles k_socket() and k_bind() calls.
     *
     * Protocol written by ksocket.c:
     *   k_socket : ip_addr is empty  ->  create a new UDP socket
     *   k_bind   : ip_addr non-empty ->  bind fd to that address
     * ---------------------------------------------------------------- */
    while (1) {
        P(semid_init);          /* block until app signals a request   */
        P(semid_net_socket);    /* lock the handshake region           */

        if (net_sockets->ip_addr[0] == '\0') {
            /* ---- socket creation ---- */
            int fd = socket(AF_INET, SOCK_DGRAM, 0);
            if (fd < 0) {
                printf("[INIT] socket() failed | %s\n", strerror(errno));
                net_sockets->sock_id  = -1;
                net_sockets->err_code = errno;
            } else {
                net_sockets->sock_id = fd;
                printf("[INIT] UDP socket ready | fd=%d\n", fd);
            }
        } else {
            /* ---- bind ---- */
            int fd = net_sockets->sock_id;
            struct sockaddr_in sa;
            memset(&sa, 0, sizeof(sa));
            sa.sin_family = AF_INET;
            sa.sin_port   = htons(net_sockets->port);

            if (inet_pton(AF_INET, net_sockets->ip_addr, &sa.sin_addr) <= 0) {
                printf("[INIT] Bad IP for bind | %s\n", net_sockets->ip_addr);
                net_sockets->sock_id  = -1;
                net_sockets->err_code = EINVAL;
            } else if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
                printf("[INIT] bind() failed | fd=%d %s:%u | %s\n",
                       fd, net_sockets->ip_addr, net_sockets->port,
                       strerror(errno));
                net_sockets->sock_id  = -1;
                net_sockets->err_code = errno;
            } else {
                printf("[INIT] bind() OK | fd=%d %s:%u\n",
                       fd, net_sockets->ip_addr, net_sockets->port);
            }
        }

        V(semid_net_socket);
        V(semid_ktp);           /* wake the waiting app process        */
    }
    return 0;
}

/*  IPC setup / teardown                                               */
static void setup_ipc(void)
{
    union semun su;

    key_t k[6];
    k[0] = ftok(IPC_PATH, KEY_A);
    k[1] = ftok(IPC_PATH, KEY_B);
    k[2] = ftok(IPC_PATH, KEY_C);
    k[3] = ftok(IPC_PATH, KEY_D);
    k[4] = ftok(IPC_PATH, KEY_E);
    k[5] = ftok(IPC_PATH, KEY_F);

    for (int i = 0; i < 6; i++) {
        if (k[i] < 0) { perror("[INIT] ftok"); exit(EXIT_FAILURE); }
    }

    shmid_net_socket = shmget(k[0], sizeof(NET_SOCKET),       IPC_CREAT|IPC_EXCL|0666);
    semid_net_socket = semget(k[1], 1,                        IPC_CREAT|IPC_EXCL|0666);
    shmid_shared_mem = shmget(k[2], sizeof(SharedMemory) * N, IPC_CREAT|IPC_EXCL|0666);
    semid_shared_mem = semget(k[3], 1,                        IPC_CREAT|IPC_EXCL|0666);
    semid_init       = semget(k[4], 1,                        IPC_CREAT|IPC_EXCL|0666);
    semid_ktp        = semget(k[5], 1,                        IPC_CREAT|IPC_EXCL|0666);

    if (shmid_net_socket<0 || semid_net_socket<0 || shmid_shared_mem<0 ||
        semid_shared_mem<0 || semid_init<0 || semid_ktp<0) {
        perror("[INIT] shmget/semget – already running?");
        exit(EXIT_FAILURE);
    }

    net_sockets = (NET_SOCKET   *)shmat(shmid_net_socket, NULL, 0);
    SM          = (SharedMemory *)shmat(shmid_shared_mem, NULL, 0);
    if (net_sockets==(void*)-1 || SM==(void*)-1) {
        perror("[INIT] shmat"); exit(EXIT_FAILURE);
    }

    memset(net_sockets, 0, sizeof(NET_SOCKET));
    for (int i = 0; i < N; i++) {
        memset(&SM[i], 0, sizeof(SharedMemory));
        SM[i].sock_info.free = 1;
        tx_time[i] = 0;
    }

    su.val = 1; semctl(semid_net_socket, 0, SETVAL, su);
    su.val = 1; semctl(semid_shared_mem, 0, SETVAL, su);
    su.val = 0; semctl(semid_init,       0, SETVAL, su);
    su.val = 0; semctl(semid_ktp,        0, SETVAL, su);

    printf("[INIT] IPC ready | shm_SM=%d shm_net=%d\n",
           shmid_shared_mem, shmid_net_socket);
}

static void teardown_ipc(void)
{
    if (SM) {
        for (int i = 0; i < N; i++)
            if (!SM[i].sock_info.free && SM[i].sock_info.udp_sockid > 0)
                close(SM[i].sock_info.udp_sockid);
        shmdt(SM);
    }
    if (net_sockets) shmdt(net_sockets);

    if (shmid_shared_mem >= 0) shmctl(shmid_shared_mem, IPC_RMID, NULL);
    if (shmid_net_socket >= 0) shmctl(shmid_net_socket, IPC_RMID, NULL);
    if (semid_shared_mem >= 0) semctl(semid_shared_mem, 0, IPC_RMID);
    if (semid_net_socket >= 0) semctl(semid_net_socket, 0, IPC_RMID);
    if (semid_init       >= 0) semctl(semid_init,       0, IPC_RMID);
    if (semid_ktp        >= 0) semctl(semid_ktp,        0, IPC_RMID);

    printf("[INIT] IPC removed. Bye.\n");
}

static void on_signal(int sig)
{
    (void)sig;
    pthread_cancel(tid_receiver);
    pthread_cancel(tid_sender);
    pthread_cancel(tid_gc);
    teardown_ipc();
    exit(0);
}

/*  emit_ack – build and send a 4-byte ACK datagram                   */
static void emit_ack(int idx, uint8_t ack_seq, uint8_t win)
{
    uint8_t pkt[4] = { (uint8_t)ACK_MSG, 0, ack_seq, win };

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(SM[idx].sock_info.dest_port);
    inet_pton(AF_INET, SM[idx].sock_info.dest_ip, &dst.sin_addr);

    sendto(SM[idx].sock_info.udp_sockid,
           pkt, sizeof(pkt), 0,
           (struct sockaddr *)&dst, sizeof(dst));
}

/*  dispatch_gratuitous_acks                                           */
/*                                                                     */
/*  Called on EVERY loop iteration of thread_R (not just on timeout). */
/*  This is the key fix: the original only checked buffer_full in the  */
/*  select() timeout branch, so if traffic kept arriving the timeout   */
/*  never fired and the window-reopen ACK was never sent.              */
static void dispatch_gratuitous_acks(void)
{
    for (int i = 0; i < N; i++) {
        if (SM[i].sock_info.free) continue;
        if (!SM[i].buffer_full)   continue;
        if (SM[i].rwnd.size == 0) continue;   /* still full – wait more */

        /* Buffer has freed up. Clear the flag and tell the sender. */
        SM[i].buffer_full = 0;
        uint8_t last_ack = (SM[i].rwnd.start == 0)
                           ? (uint8_t)(MAX_SEQ_NUM - 1)
                           : (uint8_t)(SM[i].rwnd.start - 1);

        printf("[R] Gratuitous ACK | sock=%d ack=%d rwnd=%d\n",
               i, last_ack, SM[i].rwnd.size);

        V(semid_shared_mem);
        emit_ack(i, last_ack, (uint8_t)SM[i].rwnd.size);
        P(semid_shared_mem);
    }
}

/*  handle_data_pkt – process one incoming DATA segment               */
static void handle_data_pkt(int idx, uint8_t seq,
                              const uint8_t *payload, int plen)
{
    int buf_slot = SM[idx].rwnd.slots[seq];

    /* Out-of-window or already received: re-ACK current state */
    if (buf_slot < 0 || SM[idx].recv_info.active[buf_slot]) {
        printf("[R] Duplicate/OOW DATA | sock=%d seq=%d\n", idx, seq);
        uint8_t la = (SM[idx].rwnd.start == 0)
                     ? (uint8_t)(MAX_SEQ_NUM - 1)
                     : (uint8_t)(SM[idx].rwnd.start - 1);
        V(semid_shared_mem);
        emit_ack(idx, la, (uint8_t)SM[idx].rwnd.size);
        P(semid_shared_mem);
        return;
    }

    /* Store the payload */
    int copy = (plen > MAX_MSG_SIZE) ? MAX_MSG_SIZE : plen;
    memcpy(SM[idx].recv_info.buffer[buf_slot], payload, copy);
    SM[idx].recv_info.lengths[buf_slot] = copy;
    SM[idx].recv_info.active[buf_slot]  = 1;

    /* Slide rwnd.start over any newly consecutive in-order messages */
    while (1) {
        int sl = SM[idx].rwnd.slots[SM[idx].rwnd.start];
        if (sl < 0 || !SM[idx].recv_info.active[sl]) break;
        SM[idx].rwnd.start = (SM[idx].rwnd.start + 1) % MAX_SEQ_NUM;
        SM[idx].rwnd.size--;
    }

    uint8_t last_ack = (SM[idx].rwnd.start == 0)
                       ? (uint8_t)(MAX_SEQ_NUM - 1)
                       : (uint8_t)(SM[idx].rwnd.start - 1);

    if (SM[idx].rwnd.size == 0) {
        SM[idx].buffer_full = 1;
        printf("[R] DATA | sock=%d seq=%d | buf FULL ack=%d rwnd=0\n",
               idx, seq, last_ack);
        V(semid_shared_mem);
        emit_ack(idx, last_ack, 0);
        P(semid_shared_mem);
    } else {
        printf("[R] DATA | sock=%d seq=%d | ack=%d rwnd=%d\n",
               idx, seq, last_ack, SM[idx].rwnd.size);
        V(semid_shared_mem);
        emit_ack(idx, last_ack, (uint8_t)SM[idx].rwnd.size);
        P(semid_shared_mem);
    }
}

/*  handle_ack_pkt – process one incoming ACK                         */
static void handle_ack_pkt(int idx, uint8_t ack, uint8_t rwnd)
{
    printf("[R] ACK | sock=%d ack=%d rwnd=%d\n", idx, ack, rwnd);

    /* Free every swnd slot from current start up to and including ack */
    uint8_t cur  = (uint8_t)SM[idx].swnd.start;
    uint8_t stop = (uint8_t)((ack + 1) % MAX_SEQ_NUM);

    while (cur != stop) {
        int bs = SM[idx].swnd.slots[cur];
        if (bs >= 0) {
            memset(SM[idx].send_info.buffer[bs], 0, MAX_MSG_SIZE);
            SM[idx].send_info.lengths[bs]   = 0;
            SM[idx].send_info.timestamps[cur] = -1;
            SM[idx].swnd.slots[cur]           = -1;
            SM[idx].send_info.free_slots++;
        }
        cur = (uint8_t)((cur + 1) % MAX_SEQ_NUM);
    }

    SM[idx].swnd.start = (ack + 1) % MAX_SEQ_NUM;
    SM[idx].swnd.size  = rwnd;

    printf("[R] swnd | sock=%d start=%d size=%d\n",
           idx, SM[idx].swnd.start, SM[idx].swnd.size);
}

/*  transmit_pkt – build and send one DATA datagram                   */
static void transmit_pkt(int idx, uint8_t seq, int buf_slot)
{
    int dlen = SM[idx].send_info.lengths[buf_slot];
    uint8_t pkt[4 + MAX_MSG_SIZE];
    pkt[0] = (uint8_t)DATA_MSG;
    pkt[1] = seq;
    pkt[2] = 0;
    pkt[3] = 0;
    memcpy(pkt + 4, SM[idx].send_info.buffer[buf_slot], dlen);

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(SM[idx].sock_info.dest_port);
    inet_pton(AF_INET, SM[idx].sock_info.dest_ip, &dst.sin_addr);

    V(semid_shared_mem);
    sendto(SM[idx].sock_info.udp_sockid,
           pkt, 4 + dlen, 0,
           (struct sockaddr *)&dst, sizeof(dst));
    P(semid_shared_mem);
}

/*  recv_thread (R)                                                    */
/*                                                                     */
/*  Key change vs original: dispatch_gratuitous_acks() is called on   */
/*  EVERY loop iteration – before and after select() – so a stalled   */
/*  window is always unblocked as soon as the receiver app reads a    */
/*  message, regardless of whether select() times out.                */
static void *recv_thread(void *unused)
{
    (void)unused;
    printf("[R] Receiver thread started\n");

    while (1) {

        /* ---- check for pending gratuitous ACKs first ---- */
        P(semid_shared_mem);
        dispatch_gratuitous_acks();
        V(semid_shared_mem);

        /* ---- build fd_set from active sockets ---- */
        fd_set rfds;
        FD_ZERO(&rfds);
        int maxfd = -1;

        P(semid_shared_mem);
        for (int i = 0; i < N; i++) {
            if (!SM[i].sock_info.free && SM[i].sock_info.udp_sockid > 0) {
                FD_SET(SM[i].sock_info.udp_sockid, &rfds);
                if (SM[i].sock_info.udp_sockid > maxfd)
                    maxfd = SM[i].sock_info.udp_sockid;
            }
        }
        V(semid_shared_mem);

        if (maxfd < 0) {
            struct timespec idle = { 0, 200000000L };  /* 200 ms */
            nanosleep(&idle, NULL);
            continue;
        }

        struct timeval tv = { T / 2, 0 };
        int nr = select(maxfd + 1, &rfds, NULL, NULL, &tv);

        if (nr < 0) {
            if (errno != EINTR) perror("[R] select");
            continue;
        }

        /* ---- after select timeout: re-check gratuitous ACKs ---- */
        if (nr == 0) {
            P(semid_shared_mem);
            dispatch_gratuitous_acks();
            V(semid_shared_mem);
            continue;
        }

        /* ---- readable sockets ---- */
        P(semid_shared_mem);
        for (int i = 0; i < N; i++) {
            if (SM[i].sock_info.free) continue;
            int ufd = SM[i].sock_info.udp_sockid;
            if (ufd <= 0 || !FD_ISSET(ufd, &rfds)) continue;

            uint8_t pkt[4 + MAX_MSG_SIZE];
            struct sockaddr_in src;
            socklen_t slen = sizeof(src);

            V(semid_shared_mem);
            int nb = recvfrom(ufd, pkt, sizeof(pkt), 0,
                              (struct sockaddr *)&src, &slen);
            P(semid_shared_mem);

            if (nb < 4) continue;

            if (dropMessage(DROP_PROB)) {
                printf("[R] Dropped pkt | sock=%d (simulated)\n", i);
                continue;
            }

            uint8_t type = pkt[0];
            uint8_t seq  = pkt[1];
            uint8_t ack  = pkt[2];
            uint8_t win  = pkt[3];

            if (type == DATA_MSG) {
                handle_data_pkt(i, seq, pkt + 4, nb - 4);
            } else if (type == ACK_MSG) {
                handle_ack_pkt(i, ack, win);
            }

            /* After every packet, check if buffer_full was cleared */
            dispatch_gratuitous_acks();
        }
        V(semid_shared_mem);
    }
    return NULL;
}

/*  send_thread (S)                                                    */
static void *send_thread(void *unused)
{
    (void)unused;
    printf("[S] Sender thread started\n");

    while (1) {
        struct timespec ts = { T / 2, 0 };
        nanosleep(&ts, NULL);

        time_t now = time(NULL);

        P(semid_shared_mem);
        for (int i = 0; i < N; i++) {
            if (SM[i].sock_info.free || SM[i].sock_info.udp_sockid <= 0)
                continue;

            int timed_out = (tx_time[i] != 0 &&
                             difftime(now, tx_time[i]) >= T);

            if (timed_out) {
                printf("[S] Timeout | sock=%d retransmitting\n", i);
                for (int s = 0; s < MAX_SEQ_NUM; s++) {
                    int bs = SM[i].swnd.slots[s];
                    if (bs < 0 || SM[i].send_info.timestamps[s] < 0) continue;
                    int rel = (s - SM[i].swnd.start + MAX_SEQ_NUM) % MAX_SEQ_NUM;
                    if (rel >= SM[i].swnd.size) continue;

                    transmit_pkt(i, (uint8_t)s, bs);
                    SM[i].send_info.timestamps[s] = now;
                    printf("[S] Retx | sock=%d seq=%d\n", i, s);
                }
                tx_time[i] = now;
            }

            /* Send newly queued (never-sent) messages inside the window */
            for (int k = 0; k < SM[i].swnd.size; k++) {
                if (k >= SM[i].swnd.size) break;   /* size may change mid-loop */
                int s  = (SM[i].swnd.start + k) % MAX_SEQ_NUM;
                int bs = SM[i].swnd.slots[s];
                if (bs < 0 || SM[i].send_info.timestamps[s] >= 0) continue;

                transmit_pkt(i, (uint8_t)s, bs);
                SM[i].send_info.timestamps[s] = now;
                if (tx_time[i] == 0) tx_time[i] = now;

                printf("[S] New pkt | sock=%d seq=%d len=%d wnd=[%d+%d]\n",
                       i, s, SM[i].send_info.lengths[bs],
                       SM[i].swnd.start, SM[i].swnd.size);
            }
        }
        V(semid_shared_mem);
    }
    return NULL;
}

/*  gc_thread (GC)                                                     */
static void *gc_thread(void *unused)
{
    (void)unused;
    printf("[GC] Garbage collector started\n");

    while (1) {
        sleep(T);
        P(semid_shared_mem);
        for (int i = 0; i < N; i++) {
            if (SM[i].sock_info.free) continue;
            pid_t owner = SM[i].sock_info.pid;
            if (kill(owner, 0) == -1 && errno == ESRCH) {
                printf("[GC] Reclaiming slot=%d dead_pid=%d\n", i, owner);
                int ufd = SM[i].sock_info.udp_sockid;
                if (ufd > 0) close(ufd);
                memset(&SM[i], 0, sizeof(SharedMemory));
                SM[i].sock_info.free = 1;
                tx_time[i] = 0;
            }
        }
        V(semid_shared_mem);
    }
    return NULL;
}