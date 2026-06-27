/*
==============================
Group Details:
Member 1 Name: Sharanya Baidya
Member 1 Roll number: 23CS30064
Member 2 Name: Raktim Kundu
Member 2 Roll number: 23CS30044
================================
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <arpa/inet.h>
#include "ksocket.h"

#define BUFSIZE MAX_MSG_SIZE

int main(int argc, char *argv[]) {
    if (argc != 5) {
        printf("[ERR] Usage: %s <src_ip> <src_port> <dest_ip> <dest_port>\n", argv[0]);
        return 1;
    }
    
    // create KTP socket
    int sockfd = k_socket(AF_INET, SOCK_KTP, 0);
    if (sockfd < 0) {
        perror("[ERR] k_socket failed");
        exit(1);
    }
    printf("[INFO] KTP socket created | id=%d\n", sockfd);
    
    // read args
    char src_ip[INET_ADDRSTRLEN], dest_ip[INET_ADDRSTRLEN];
    strcpy(src_ip, argv[1]);
    strcpy(dest_ip, argv[3]);
    uint16_t src_port = atoi(argv[2]);
    uint16_t dest_port = atoi(argv[4]);
    
    // bind socket
    if (k_bind(src_ip, src_port, dest_ip, dest_port) < 0) {
        perror("[ERR] k_bind failed");
        exit(1);
    }
    printf("[INFO] Bound | %s:%d <- %s:%d\n", src_ip, src_port, dest_ip, dest_port);
    
    // output file
    char filename[100];
    sprintf(filename, "received_file_%d.txt", src_port);
    
    int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        perror("[ERR] open failed");
        exit(1);
    }
    printf("[INFO] Output file created | %s\n", filename);
    
    struct sockaddr_in src_addr;
    socklen_t addrlen = sizeof(src_addr);
    
    char buffer[BUFSIZE];
    int packet_count = 0;
    int total_bytes = 0;
    int recv_bytes;
    
    // receive loop
    while (1) {
        while ((recv_bytes = k_recvfrom(sockfd, buffer, BUFSIZE, 0,
                            (struct sockaddr *)&src_addr, &addrlen)) < 0) {
            if (errno == ENOMESSAGE) {
                usleep(100000);
                continue;
            }
            perror("[ERR] k_recvfrom failed");
            exit(1);
        }
        
        printf("[INFO] Received packet #%d | size=%d bytes\n", ++packet_count, recv_bytes);
        
        // EOF check
        if (recv_bytes == 1 && buffer[0] == '#') {
            printf("[INFO] EOF received | transfer complete\n");
            break;
        }
        
        if (write(fd, buffer, recv_bytes) != recv_bytes) {
            perror("[ERR] write failed");
            exit(1);
        }
        
        total_bytes += recv_bytes;
        printf("[INFO] Wrote %d bytes | total=%d\n", recv_bytes, total_bytes);
    }
    
    close(fd);
    printf("[INFO] Transfer summary | bytes=%d packets=%d\n", total_bytes, packet_count - 1);
    
    if (k_close(sockfd) < 0) {
        perror("[ERR] k_close failed");
        exit(1);
    }
    printf("[INFO] Socket closed\n");
    
    return 0;
}