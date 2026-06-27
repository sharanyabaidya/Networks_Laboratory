/*
==============================
Group Details:
Member 1 Name: Sharanya Baidya
Member 1 Roll number: 23CS30064
Member 2 Name: Raktim Kundu
Member 2 Roll number: 23CS30044
================================
*/

#ifndef KSOCKET_H
#define KSOCKET_H

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <errno.h>
#include <sys/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/sem.h>
#include <time.h>

// Configuration parameters
#define T           5       // Timeout period in seconds
#define DROP_PROB   0.1f    // Message drop probability
#define SOCK_KTP    200     // Socket type for KTP (200 avoids collision with SOCK_RAW=3)
#define N           10      // Maximum number of KTP sockets
#define MAX_MSG_SIZE 512    // Fixed message size in bytes
#define MAX_SEQ_NUM 256     // Maximum sequence number (8 bits)
#define BUFFER_SIZE 10      // Size of buffer (in number of messages)

// Semaphore P/V macros
#define P(s) semop(s, &sem_decrement, 1)
#define V(s) semop(s, &sem_increment, 1)

// Custom error codes
#define ENOTBOUND   200     // Not bound to destination
#define ENOSPACE    201     // No space available
#define ENOMESSAGE  202     // No message available

// Message types
#define DATA_MSG 1
#define ACK_MSG  2

// Flow control window
typedef struct window {
    int slots[MAX_SEQ_NUM]; // Maps seq number -> buffer index, -1 if unused
    int size;               // Current window size
    int start;              // Start sequence number of the window
} window;

// Handshake area between app process and init process
typedef struct net_socket {
    int      sock_id;                  // UDP socket fd (set by init); -1 on error
    char     ip_addr[INET_ADDRSTRLEN]; // Source IP for bind request
    uint16_t port;                     // Source port for bind request
    int      err_code;                 // errno on failure
} NET_SOCKET;

// Per-socket identity stored in shared memory
typedef struct ktp_socket {
    int      free;                       // 1 = slot available
    pid_t    pid;                        // Owning process PID
    int      udp_sockid;                 // Underlying UDP socket fd
    char     dest_ip[INET_ADDRSTRLEN];   // Remote peer IP (set by k_bind)
    uint16_t dest_port;                  // Remote peer port (set by k_bind)
} ktp_socket;

// Sender-side buffer and metadata
typedef struct send_buffer {
    char   buffer[BUFFER_SIZE][MAX_MSG_SIZE];
    int    free_slots;
    int    lengths[BUFFER_SIZE];
    time_t timestamps[MAX_SEQ_NUM]; // -1 = not yet sent
} send_buffer;

// Receiver-side buffer and metadata
typedef struct recv_buffer {
    char buffer[BUFFER_SIZE][MAX_MSG_SIZE];
    int  active[BUFFER_SIZE];   // 1 = slot has valid data
    int  lengths[BUFFER_SIZE];
    int  base_idx;              // Oldest unread message index
} recv_buffer;

// One entry per KTP socket in shared memory
typedef struct SharedMemory {
    ktp_socket  sock_info;
    send_buffer send_info;
    recv_buffer recv_info;
    window      swnd;
    window      rwnd;
    int         buffer_full; // 1 = recv buffer was full; R sends gratuitous ACK when space frees
} SharedMemory;

// Globals – defined in ksocket.c, extern everywhere else
extern SharedMemory    *SM;
extern NET_SOCKET      *net_sockets;
extern struct sembuf    sem_decrement, sem_increment;
extern int semid_shared_mem, semid_net_socket;
extern int shmid_shared_mem, shmid_net_socket;
extern int semid_init, semid_ktp;

// IPC keys
#define IPC_PATH "/home"
#define KEY_A 'A'
#define KEY_B 'B'
#define KEY_C 'C'
#define KEY_D 'D'
#define KEY_E 'E'
#define KEY_F 'F'

// Public API
int     k_socket  (int domain, int type, int protocol);
int     k_bind    (char src_ip[], uint16_t src_port,
                   char dest_ip[], uint16_t dest_port);
ssize_t k_sendto  (int sockfd, const void *buf, size_t len, int flags,
                   const struct sockaddr *dest_addr, socklen_t addrlen);
ssize_t k_recvfrom(int sockfd, void *buf, size_t len, int flags,
                   struct sockaddr *src_addr, socklen_t *addrlen);
int     k_close   (int sockfd);
int     dropMessage(float prob);
void    init_sembuf(void);

#endif // KSOCKET_H