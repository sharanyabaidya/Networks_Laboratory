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
    
    // read input args
    char src_ip[INET_ADDRSTRLEN], dest_ip[INET_ADDRSTRLEN];
    strcpy(src_ip, argv[1]);
    strcpy(dest_ip, argv[3]);
    uint16_t src_port = atoi(argv[2]);
    uint16_t dest_port = atoi(argv[4]);
    
    // bind to local and remote
    if (k_bind(src_ip, src_port, dest_ip, dest_port) < 0) {
        perror("[ERR] k_bind failed");
        exit(1);
    }
    printf("[INFO] Bound | %s:%d -> %s:%d\n", src_ip, src_port, dest_ip, dest_port);
    
    // destination address for send
    struct sockaddr_in dest_addr;
    memset(&dest_addr, 0, sizeof(dest_addr));
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(dest_port);
    inet_pton(AF_INET, dest_ip, &(dest_addr.sin_addr));
    
    // open file to send
    int fd = open("file.txt", O_RDONLY);
    if (fd < 0) {
        perror("[ERR] open failed");
        exit(1);
    }
    printf("[INFO] File opened | starting transfer\n");
    
    char buffer[BUFSIZE];
    int packet_count = 0;
    int read_bytes, sent_bytes;
    
    // read and send
    while ((read_bytes = read(fd, buffer, BUFSIZE)) > 0) {
        printf("[INFO] Sending packet #%d | size=%d bytes\n", packet_count + 1, read_bytes);
        
        while ((sent_bytes = k_sendto(sockfd, buffer, read_bytes, 0, 
                           (struct sockaddr *)&dest_addr, sizeof(dest_addr))) < 0) {
            if (errno == ENOSPACE) {
                // Window closed or buffer full: wait T/2 seconds so the
                // gratuitous ACK from the receiver has time to arrive and
                // reopen the send window before we retry.
                printf("[FLOW] Send buffer full / window closed | retrying...\n");
                sleep(T / 2 + 1);
                continue;
            }
            perror("[ERR] k_sendto failed");
            exit(1);
        }
        
        printf("[INFO] Packet #%d queued | bytes=%d\n", ++packet_count, sent_bytes);
    }
    
    if (read_bytes < 0) {
        perror("[ERR] read failed");
        exit(1);
    }
    
    // send EOF marker
    buffer[0] = '#';
    while ((sent_bytes = k_sendto(sockfd, buffer, 1, 0, 
                       (struct sockaddr *)&dest_addr, sizeof(dest_addr))) < 0) {
        if (errno == ENOSPACE) {
            printf("[FLOW] Waiting to send EOF...\n");
            sleep(T / 2 + 1);
            continue;
        }
        perror("[ERR] EOF send failed");
        exit(1);
    }
    
    printf("[INFO] EOF sent | transfer complete\n");
    printf("[INFO] Total packets sent | count=%d\n", packet_count);
    
    close(fd);
    
    printf("[INFO] Waiting for final ACKs...\n");
    sleep(10);
    
    if (k_close(sockfd) < 0) {
        perror("[ERR] k_close failed");
        exit(1);
    }
    printf("[INFO] Socket closed\n");
    
    return 0;
}