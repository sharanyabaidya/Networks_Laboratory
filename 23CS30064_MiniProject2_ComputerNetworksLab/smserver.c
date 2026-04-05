/*
Mini-Project 2 - Simple Mail Server 
Name:- Sharanya Baidya
Roll no.:- 23CS30064
Course:- Networks Laboratory
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <signal.h>
#include <sys/types.h>
#include <errno.h>
#include <sys/select.h>
#include <fcntl.h>
#include <time.h>
#include <sys/stat.h>

#define MAX 1024
#define MAX_CLIENTS 100
#define MAX_USERS 100
#define MAX_RECIP 20
#define MAX_BODY 65536
#define BUFFER_SIZE 1024   

#define WAIT 0
#define SEND 1
#define RECV 2

#define SMTP_FROM 0
#define SMTP_TO   1
#define SMTP_SUB  2
#define SMTP_BODY 3

#define LOG(fmt, ...) do { \
    time_t now = time(NULL); \
    struct tm *tm_info = localtime(&now); \
    char timebuf[32]; \
    strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", tm_info); \
    printf("[%s] " fmt, timebuf, ##__VA_ARGS__); \
} while(0)

/* ================= STRUCTS ================= */
typedef struct {
    int fd;
    char buffer[BUFFER_SIZE];   
    int buf_len;

    int state;
    time_t connect_time;
    int state_SMTP2;

    char from[128];
    char subject[128];

    char recipients[MAX_RECIP][128];
    int recip_count;

    char body[MAX_BODY];   
    int body_len;

    char username[128];
    int authenticated;
    int auth_attempts;
    char nonce[16];
} Client;

typedef struct {
    char username[128];
    char password[128];
} USER;

USER users[MAX_USERS];
Client clients[MAX_CLIENTS];
int mail_id[MAX_USERS];
int count = 0;

fd_set master_set;
int listenfd, maxfd;

/* ================= NON-BLOCK ================= */
unsigned long djb2(const char *str) {
    unsigned long hash = 5381;
    int c;
    while ((c = *str++))
        hash = ((hash << 5) + hash) + c;
    return hash;
}
void gen_nonce(char *nonce) {
    char *chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (int i = 0; i < 8; i++) {
        nonce[i] = chars[rand() % 62];
    }
    nonce[8] = '\0';
}

void set_nonblocking(int fd) {
    int flags = fcntl(fd, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* ================= BUFFER ================= */
int append_to_buffer(Client *c, char *data, int len) {
    if (c->buf_len + len >= BUFFER_SIZE) return -1;
    memcpy(c->buffer + c->buf_len, data, len);
    c->buf_len += len;
    return 0;
}

int extract_line(Client *c, char *out) {
    for (int i = 0; i < c->buf_len - 1; i++) {
        if (c->buffer[i] == '\r' && c->buffer[i+1] == '\n') {
            int len = i;
            memcpy(out, c->buffer, len);
            out[len] = '\0';

            int rem = c->buf_len - (i + 2);
            memmove(c->buffer, c->buffer + i + 2, rem);
            c->buf_len = rem;

            return 1;
        }
    }
    return 0;
}
int write_proper(int fd, const char *msg) {
    char buffer[1024];

    memset(buffer, 0, sizeof(buffer));
    snprintf(buffer, sizeof(buffer), "%s", msg);

    int total = 0;
    int len = strlen(buffer);

    while (total < len) {
        int n = write(fd, buffer + total, len - total);
        if (n <= 0) return -1;
        total += n;
    }
    return total;
}
/* ================= REMOVE CLIENT ================= */
void remove_client(int i) {
    if(clients[i].fd == -1) return;
    LOG("Client disconnected (fd=%d)\n", clients[i].fd);  //  LOG
    close(clients[i].fd);
    FD_CLR(clients[i].fd, &master_set);
    clients[i].fd = -1;
    clients[i].buf_len = 0;
}

/* ================= WRITE EMAIL ================= */
void write_email_file(Client *c, char *body) {
    time_t now = time(NULL);
    char date[64];
    strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", localtime(&now));
    //Print the mail deleviered from to the recipients with count
    //Print like Mail delieverd from "from" to [recipients list sep by comma] [%d recipeients]
    char recipients[MAX];
    memset(recipients, 0, sizeof(recipients));
    for(int r = 0; r<c->recip_count; r++) {
        //First create a string of recipients 
        sprintf(recipients+strlen(recipients), "%s%s", c->recipients[r], (r != c->recip_count - 1) ? ", " : "");
    }
    LOG("Mail delivered from %s to [%s] (%d recipients)\n", c->from, recipients, c->recip_count);
    for (int r = 0; r < c->recip_count; r++) {

        int user_index = -1;
        for(int u = 0; u < count; u++) {
            if(strcmp(users[u].username, c->recipients[r]) == 0) {
                user_index = u;
                break;
            }
        }

        if(user_index == -1) continue;
        
        mail_id[user_index]++;
        char path[256];
        snprintf(path, sizeof(path), "mailboxes/%s/%d.txt",
                c->recipients[r], mail_id[user_index]);

        FILE *fp = fopen(path, "w");
        if (!fp){
            fprintf(stderr,"File creation error.\n");
            continue;
        } 

        fprintf(fp, "From: %s\r\n", c->from);

        fprintf(fp, "To: ");
        for (int i = 0; i < c->recip_count; i++) {
            fprintf(fp, "%s%s", c->recipients[i],
                    (i != c->recip_count - 1) ? "," : "");
        }
        fprintf(fp, "\r\n");

        fprintf(fp, "Subject: %s\r\n", c->subject);
        fprintf(fp, "Date: %s\r\n", date);
        fprintf(fp, "---\r\n");

        fwrite(body, 1, strlen(body), fp);
        fclose(fp);
    }
}
void trim_newline(char *s) {
    s[strcspn(s, "\r\n")] = '\0';
}

/* ================= PROCESS LINE ================= */
void process_line(int i, char *line) {
    Client *c = &clients[i];
    int fd = c->fd;

    if (c->state_SMTP2 == SMTP_BODY) {

        if (strcmp(line, ".") == 0) {
            write_email_file(c, c->body);

           // LOG("Client: Mail delivered to %d recipients\n", fd, c->recip_count);

            char msg[100];
            sprintf(msg, "OK Delivered to %d mailboxes\r\n", c->recip_count);
            write_proper(fd, msg);

            c->body_len = 0;
            c->recip_count = 0;
            c->state_SMTP2 = SMTP_FROM;
            return;
        }

        if (line[0] == '.' && line[1] != '\0') line++;

        int len = strlen(line);

        if (c->body_len + len + 2 >= MAX_BODY) {
            write_proper(fd, "ERR Body too large\r\n");
            LOG("Client: Body too large\n");
            c->body_len = 0;
            c->state_SMTP2 = SMTP_FROM;
            return;
        }

        memcpy(c->body + c->body_len, line, len);
        c->body_len += len;
        c->body[c->body_len++] = '\r';
        c->body[c->body_len++] = '\n';
        return;
    }

    if (c->state == WAIT) {
        if (strcmp(line, "MODE SEND") == 0) {
            LOG("Client selected MODE SEND\n");
            c->state = SEND;
            c->state_SMTP2 = SMTP_FROM;
            write_proper(fd, "OK\r\n");
        }
        else if(strcmp(line, "MODE RECV") == 0) {
            LOG("Client selected MODE RECV\n");

            c->state = RECV;
            c->authenticated = 0;
            c->auth_attempts = 0;

            gen_nonce(c->nonce);

            char msg[100];
            sprintf(msg, "AUTH REQUIRED %s\r\n", c->nonce);
            write_proper(fd, "OK\r\n");
            write_proper(fd, msg);
        }
        else if(strcmp(line,"QUIT") == 0) {
            LOG("Client disconnected\n");
            write_proper(fd,"BYE\r\n");

            remove_client(i);
        }
        return;
    }
    else if(c->state == SEND) {
        if (strncmp(line, "FROM ", 5) == 0 && c->state_SMTP2 == SMTP_FROM) {
            strcpy(c->from, line + 5);
            //LOG("Client %d: FROM = %s\n", fd, c->from);
            write_proper(fd, "OK Sender accepted\r\n");
            c->state_SMTP2 = SMTP_TO;
            c->recip_count = 0;
        }
        else if (strncmp(line, "TO ", 3) == 0 && c->state_SMTP2 == SMTP_TO) {
            char *user = line + 3;

            for (int i = 0; i < strlen(user); i++)
                user[i] = tolower(user[i]);

            int found = 0;
            for (int u = 0; u < count; u++) {
                if (strcmp(users[u].username, user) == 0) {
                    found = 1;
                    break;
                }
            }

            if (found) {
                // LOG("Client %d: TO = %s (accepted)\n", fd, user);
                strcpy(c->recipients[c->recip_count++], user);
                write_proper(fd, "OK Recipient accepted\r\n");
            } 
            else {
                write_proper(fd, "ERR No such user\r\n");
            }
        }
        else if (strncmp(line, "SUB", 3) == 0 && c->state_SMTP2 == SMTP_TO) {
            strcpy(c->subject, strlen(line) > 4 ? line + 4 : "(no subject)");
            //LOG("Client %d: SUBJECT = %s\n", fd, c->subject);
            write_proper(fd, "OK Subject accepted\r\n");
            c->state_SMTP2 = SMTP_SUB;
        }
        else if (strcmp(line, "BODY") == 0 && c->state_SMTP2 == SMTP_SUB) {
        // LOG("Client %d: Receiving BODY...\n", fd);
            if(c->recip_count == 0) {
                write_proper(fd, "ERR No recipients\r\n");
                return;
            }
            write_proper(fd, "OK Send body,end with CRLF.CRLF\r\n");
            c->state_SMTP2 = SMTP_BODY;
            c->body_len = 0;
        }
        else if (strcmp(line, "QUIT") == 0) {
           // LOG("Client disconnected\n");
            write_proper(fd, "BYE\r\n");
            remove_client(i);
        }
        else {
            write_proper(fd,"ERR Bad sequence\r\n");
        }
    }
    else if(c->state == RECV) {

        // ================= AUTH =================
        if (!c->authenticated) {

            if (strncmp(line, "AUTH ", 5) == 0) {

                char user[128];
                unsigned long recv_hash;

                sscanf(line + 5, "%s %lu", user, &recv_hash);

                int found = -1;
                for (int u = 0; u < count; u++) {
                    if (strcmp(users[u].username, user) == 0) {
                        found = u;
                        break;
                    }
                }
                
                if (found != -1) {
                    char combined[256];
                    sprintf(combined, "%s%s", users[found].password, c->nonce);

                    unsigned long calc_hash = djb2(combined);

                    if (calc_hash == recv_hash) {
                        c->authenticated = 1;
                        strcpy(c->username, user);

                        LOG("Authentication successful for user %s\n", user);

                        char msg[128*2];
                        sprintf(msg, "OK Welcome %s\r\n", user);
                        write_proper(fd, msg);
                        return;
                    }
                }

                c->auth_attempts++;
                LOG("Auth attempt %d for user %s\n", c->auth_attempts, user);

                if (c->auth_attempts >= 3) {
                    write_proper(fd, "ERR Too many failures\r\n");
                    remove_client(i);
                }
                else {
                    write_proper(fd, "ERR Authentication failed\r\n");
                }
            }
            return;
        }

        // ================= AFTER AUTH =================

        // COUNT
        if (strcmp(line, "COUNT") == 0) {
            char path[256];
            sprintf(path, "mailboxes/%s", c->username);

            int cnt = 0;
            for (int id = 1; id <= 10000; id++) {
                char file[300];
                sprintf(file, "%s/%d.txt", path, id);
                FILE *fp = fopen(file, "r");
                if (fp) {
                    cnt++;
                    fclose(fp);
                }
            }

            char msg[100];
            sprintf(msg, "OK %d\r\n", cnt);
            write_proper(fd, msg);
        }

        // LIST
        else if (strcmp(line, "LIST") == 0) {

            char path[256];
            sprintf(path, "mailboxes/%s", c->username);

            int cnt = 0;
            for (int id = 1; id <= 10000; id++) {
                char file[300];
                sprintf(file, "%s/%d.txt", path, id);
                FILE *fp = fopen(file, "r");
                if (fp) {
                    cnt++;
                    fclose(fp);
                }
            }

            char msg[100];
            sprintf(msg, "OK %d messages\r\n", cnt);
            write_proper(fd, msg);

            for (int id = 1; id <= 10000; id++) {
                char file[300];
                sprintf(file, "%s/%d.txt", path, id);

                FILE *fp = fopen(file, "r");
                if (!fp) continue;

                char from[128], subject[128], date[128],to[128];

                //char from[128], to[128], subject[128], date[128];

                fgets(from, sizeof(from), fp);
                fgets(to, sizeof(to), fp);
                fgets(subject, sizeof(subject), fp);
                fgets(date, sizeof(date), fp);

                // REMOVE NEWLINES
                trim_newline(from);
                trim_newline(subject);
                trim_newline(date);

                // remove prefixes
                char *from_val = from + 6;      // "From: "
                char *subject_val = subject + 9; // "Subject: "
                char *date_val = date + 6;      // "Date: "

                char out[512];
                sprintf(out, "%d\t%s\t%s\t%s\r\n",
                        id, from_val, subject_val, date_val);

                write_proper(fd, out);

                fclose(fp);
            }

            write_proper(fd, ".\r\n");
        }
        // READ
        else if (strncmp(line, "READ ", 5) == 0) {

            int id = atoi(line + 5);

            char file[300];
            sprintf(file, "mailboxes/%s/%d.txt", c->username, id);

            FILE *fp = fopen(file, "r");
            if (!fp) {
                write_proper(fd, "ERR No such message\r\n");
                return;
            }

            write_proper(fd, "OK\r\n");

            char linebuf[512];
            while (fgets(linebuf, sizeof(linebuf), fp)) {
                if (linebuf[0] == '.') {
                    write_proper(fd, ".");   // extra dot
                }
                write_proper(fd, linebuf);
            }

            write_proper(fd, ".\r\n");
            fclose(fp);

            LOG("User %s READ message %d\n", c->username, id);
        }
        // DELETE
        else if (strncmp(line, "DELETE ", 7) == 0) {

            int id = atoi(line + 7);

            char file[300];
            sprintf(file, "mailboxes/%s/%d.txt", c->username, id);

            if (remove(file) == 0) {
                write_proper(fd, "OK Deleted\r\n");
                LOG("User %s DELETE message %d\n", c->username, id);
            } else {
                write_proper(fd, "ERR No such message\r\n");
            }
        }
        // QUIT
        else if (strcmp(line, "QUIT") == 0) {
            LOG("Client logged out.\n");
            write_proper(fd, "BYE\r\n");
            remove_client(i);
        }

        else {
            write_proper(fd, "ERR Unknown command\r\n");
        }
    }
}

/* ================= SERVER ================= */
void setup_server(int port) {
    listenfd = socket(AF_INET, SOCK_STREAM, 0);
    set_nonblocking(listenfd);

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    bind(listenfd, (struct sockaddr*)&addr, sizeof(addr));
    listen(listenfd, 10);

    LOG("Sever started on port: %d\n",port);
}

void handle_new_connection() {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);

    int fd = accept(listenfd, (struct sockaddr*)&addr, &len);
    if (fd < 0) return;
    //Print which client accepting
    LOG("New conncetion from %s:%d\n", inet_ntoa(addr.sin_addr), ntohs(addr.sin_port));
    set_nonblocking(fd);

    send(fd, "WELCOME SimpleMail v1.0\r\n", 27, 0);

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd < 0) {
            clients[i].fd = fd;
            clients[i].state = WAIT;
            clients[i].buf_len = 0;
            clients[i].connect_time = time(NULL);

            FD_SET(fd, &master_set);
            if (fd > maxfd) maxfd = fd;
            break;
        }
    }
}

void read_user_file(const char *fname) {
    FILE *fp = fopen(fname, "r");
    if (fp == NULL) {
        LOG("Userfile not found! Server can't start.\n");
        exit(1);
    }

    count = 0;

    while (fscanf(fp, "%s %s",
                  users[count].username,
                  users[count].password) == 2) {
        count++;
    }

    fclose(fp);

    LOG("Loaded %d users from %s\n", count, fname);
}
void create_dir(const char *path) {
    if (mkdir(path, 0777) == -1) {
        if (errno == EEXIST) {
            // Directory already exists → OK
            return;
        } else {
            perror("mkdir failed");
        }
    }
}
void create_directories() {
    char path[256];

    // mailboxes/
    create_dir("mailboxes");

    // mailboxes/<username>/
    for (int i = 0; i < count; i++) {
        snprintf(path, sizeof(path), "mailboxes/%s", users[i].username);
        create_dir(path); //Ignore if already created
    }

    LOG("Mailbox directories created\n");

    
}
/* ================= MAIN ================= */
int main(int argc, char *argv[]) {
    if (argc < 3) {
        printf("Usage: ./smserver <port> <userfile>\n");
        exit(1);
    }
    read_user_file(argv[2]);     
    create_directories();        

    // initialize mail ids
    for (int i = 0; i < count; i++) {
        int max_id = 0; char path[MAX];
        //Check the current directory
        for (int id = 1; id <= 10000; id++) { //Assuming max
            sprintf(path, "mailboxes/%s/%d.txt",users[i].username, id);
            FILE *fp = fopen(path, "r");
            if (fp) {
                max_id = id;
                fclose(fp);
            }
        }
        mail_id[i] = max_id;
        printf("Username: %s, Id: %d\n",users[i].username,mail_id[i]);
    }
        

    setup_server(atoi(argv[1]));

    for (int i = 0; i < MAX_CLIENTS; i++) clients[i].fd = -1;

    FD_ZERO(&master_set);
    FD_SET(listenfd, &master_set);
    maxfd = listenfd;

    while (1) {
        fd_set read_set = master_set;
        time_t now = time(NULL);

        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].fd >= 0 &&
                clients[i].state == WAIT &&
                (now - clients[i].connect_time) >= 30) {

                LOG("Client timeout (no MODE within 30s)\n");

                write(clients[i].fd, "ERR Timeout\r\n", 13);

                remove_client(i);
            }
        }
        select(maxfd + 1, &read_set, NULL, NULL, NULL);

        if (FD_ISSET(listenfd, &read_set)) {
            handle_new_connection();
        }

        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].fd >= 0 &&
                FD_ISSET(clients[i].fd, &read_set)) {

                int fd = clients[i].fd;   

                char temp[512];
                int n = read(fd, temp, sizeof(temp));

                if (n <= 0) {
                    if(errno == EAGAIN || errno == EWOULDBLOCK) {
                        continue;
                    }
                    else if(n==0) {
                        remove_client(i);
                    }
                    else {
                        perror("read failed");
                        //remove_client(i);
                    }
                    continue;
                }
                append_to_buffer(&clients[i], temp, n);

                char line[1024];
                while (extract_line(&clients[i], line)) {
                    process_line(i, line);
                }
            }
        }
    }
}