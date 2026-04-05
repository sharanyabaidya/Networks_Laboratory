/*
Mini-Project 2 - Simple Mail Client side
Name:- Sharanya Baidya
Roll no.:- 23CS30064
Course:- Networks Laboratory
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#define MAX 1024

int sockfd;

/* ================= SEND ================= */
void send_line(char *msg) {
    char buf[MAX];
    sprintf(buf, "%s\r\n", msg);
    write(sockfd, buf, strlen(buf));
}

/* ================= READ ================= */
int read_line(char *out) {
    char ch;
    int i = 0;

    while (read(sockfd, &ch, 1) > 0) {
        if (ch == '\r') continue;
        if (ch == '\n') {
            out[i] = '\0';
            return 1;
        }
        out[i++] = ch;
    }
    return i; //Return the number of bytes read
}

/* ================= SMTP2 FLOW ================= */
void send_mail() {
    char msg[MAX], resp[MAX], cmd[MAX*2];

    // MODE SEND
    send_line("MODE SEND");
    read_line(resp); // OK

    // FROM
    printf("\nFrom (your name): ");
    fgets(msg, MAX, stdin);
    msg[strcspn(msg, "\n")] = 0;

    sprintf(cmd, "FROM %s", msg);
    send_line(cmd);
    read_line(resp);

    // TO
    int valid = 0;

    while (1) {
        printf("\nTo (recipient username, empty line to finish): ");
        fgets(msg, MAX, stdin);
        msg[strcspn(msg, "\n")] = 0;

        if (strlen(msg) == 0) break;

        sprintf(cmd, "TO %s", msg);
        send_line(cmd);

        read_line(resp);

        if (strncmp(resp, "OK", 2) == 0) {
            printf("\n-> Recipient '%s' accepted.\n", msg);
            valid++;
        } else {
            printf("\n-> Error: user '%s' does not exist on this server.\n", msg);
        }
    }


    // SUBJECT
    printf("\nSubject: ");
    fgets(msg, MAX, stdin);
    msg[strcspn(msg, "\n")] = 0;

    sprintf(cmd, "SUB %s", msg);
    send_line(cmd);
    read_line(resp);

    // BODY
    send_line("BODY");
    read_line(resp);

    if(strncmp(resp, "ERR", 3) == 0) {
        printf("\nError: %s\n", resp);
        return;
    }

    printf("\nBody (type '.' on a line by itself to finish):\n");

    while (1) {
        fgets(msg, MAX, stdin);
        msg[strcspn(msg, "\n")] = 0;
        char fmsg[MAX+1];
        if(msg[0]=='.' && strlen(msg)>1) {
            //Prepend one full stop to msg and send that
            sprintf(fmsg,".%s",msg);
            send_line(fmsg);
        }
        else 
            send_line(msg);

        if (strcmp(msg, ".") == 0)
            break;
    }

    // DELIVERY RESPONSE
    read_line(resp);

    int count = 0;
    sscanf(resp, "OK Delivered to %d", &count);

    if(count == 1) printf("\nMail delivered to 1 recipient.\n");
    else printf("\nMail delivered to %d recipients.\n", count);
    fflush(stdout);
    // QUIT (IMPORTANT as per spec)
   send_line("QUIT");
   read_line(resp);
   printf("Returning to menu...\n"); fflush(stdout);
}
unsigned long djb2(const char *str) {
    unsigned long hash = 5381;
    int c;
    while ((c = *str++))
        hash = ((hash << 5) + hash) + c;
    return hash;
}

void recv_mail() {
    char resp[MAX], msg[MAX], cmd[MAX*2];

    // MODE RECV
    send_line("MODE RECV");
    read_line(resp); // OK

    // AUTH REQUIRED <nonce>
    read_line(resp);

    char nonce[32];
    sscanf(resp, "AUTH REQUIRED %s", nonce);

    int attempts = 0;

    while (attempts < 3) {

        char user[128], pass[128];

        printf("\nUsername: ");
        fgets(user, sizeof(user), stdin);
        user[strcspn(user, "\n")] = 0;

        printf("Password: ");
        fgets(pass, sizeof(pass), stdin);
        pass[strcspn(pass, "\n")] = 0;

        // compute hash = djb2(password + nonce)
        char combined[256];
        sprintf(combined, "%s%s", pass, nonce);

        unsigned long h = djb2(combined);

        sprintf(cmd, "AUTH %s %lu", user, h);
        send_line(cmd);

        read_line(resp);
        //printf("We love you.");
        if (strncmp(resp, "OK", 2) == 0) {
            printf("\nWelcome, %s!\n", user);
            break;
        } 
        else {
            printf("\n%s. Please try again.\n", resp);
            attempts++;
        }
    }

    if (attempts == 3) {
        printf("\n%s. Client disconnected\n", resp);
        return;
    }

    // ================= MAILBOX MENU =================
    while (1) {

        // COUNT first
        send_line("COUNT");
        read_line(resp);

        int count = 0;
        sscanf(resp, "OK %d", &count);

        printf("\nMailbox (%d messages)\n", count);
        printf("1. List all messages\n");
        printf("2. Read a message\n");
        printf("3. Delete a message\n");
        printf("4. Logout\n> ");

        char choice[10];
        fgets(choice, sizeof(choice), stdin);

        // ================= LIST =================
        if (choice[0] == '1') {

            send_line("LIST");
            read_line(resp); // OK <count>

            printf("\nID\tFrom\tSubject\tDate\n");
            printf("---------------------------------------------\n");

            while (1) {
                read_line(resp);
                if (strcmp(resp, ".") == 0) break;

                printf("%s\n", resp);
            }
        }

        // ================= READ =================
        else if (choice[0] == '2') {

            printf("\nEnter message ID: ");
            fgets(msg, sizeof(msg), stdin);
            msg[strcspn(msg, "\n")] = 0;

            sprintf(cmd, "READ %s", msg);
            send_line(cmd);

            read_line(resp);

            if (strncmp(resp, "OK", 2) != 0) {
                printf("\nError: No such message.\n");
                continue;
            }

            printf("\n");

            while (1) {
                read_line(resp);
                if (strcmp(resp, ".") == 0) break;

                printf("%s\n", resp);
            }
        }

        // ================= DELETE =================
        else if (choice[0] == '3') {

            printf("\nEnter message ID: ");
            fgets(msg, sizeof(msg), stdin);
            msg[strcspn(msg, "\n")] = 0;

            sprintf(cmd, "DELETE %s", msg);
            send_line(cmd);

            read_line(resp);

            if (strncmp(resp, "OK", 2) == 0) {
                printf("\nMessage %s deleted.\n", msg);
            } else {
                printf("\nError: No such message.\n");
            }
        }

        // ================= LOGOUT =================
        else if (choice[0] == '4') {
            send_line("QUIT");
            read_line(resp);
            printf("\nLogged out.\n");
            break;
        }
        else {
            printf("\nInvalid choice.\n");
        }
    }
}
void clear_stdin() {
    int c;
    while ((c = getchar()) != '\n' && c != EOF);
}
/* ================= MAIN ================= */
int main(int argc, char *argv[]) {

    if (argc < 3) {
        printf("\nUsage: ./smclient <ip> <port>\n");
        return 0;
    }

    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons(atoi(argv[2]));
    inet_pton(AF_INET, argv[1], &server.sin_addr);

    printf("\nConnected to SimpleMail server.\n");

    while (1) {

        printf("\n1. Send a mail\n2. Check my mailbox\n3. Quit\n> ");
       // printf("\n1. Send a mail\n2. Check my mailbox\n3. Quit\n> ");

        //clear_stdin();   //  ADD THIS

//fgets(choice, sizeof(choice), stdin);
        char choice[10];
        fgets(choice, sizeof(choice), stdin);
        if (choice[0] == '\n') continue;   //  skip empty input
        if (choice[0] == '1' || choice[0] == '2') {

            // CREATE NEW SOCKET EVERY TIME
            sockfd = socket(AF_INET, SOCK_STREAM, 0);

            if(connect(sockfd, (struct sockaddr*)&server, sizeof(server)) < 0) {
                perror("connect failed");
                close(sockfd);
                continue;
            }

            // NOW read welcome
            char resp[MAX];
            read_line(resp);
            if(choice[0]=='1') send_mail();
            else recv_mail();

            //CLOSE AFTER USE
            close(sockfd);
        }
        else if (choice[0] == '3') {
            printf("\nGoodbye.\n");
            break;
        }
    }

    return 0;
}