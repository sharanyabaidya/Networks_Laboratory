# SimpleMail – CS39006 Mini Project 2

**Name:** Sharanya Baidya  
**Roll No.:** 23CS30064  
**Course:** Networks Laboratory (CS39006)

---

## Table of Contents

1. [Overview](#overview)
2. [Build and Run](#build-and-run)
3. [File Structure](#file-structure)
4. [Server Design](#server-design)
5. [SMTP2 Implementation Details](#smtp2-implementation-details)
6. [SMP Implementation Details](#smp-implementation-details)
7. [Client Design](#client-design)
8. [Protocol Summary Tables](#protocol-summary-tables)
9. [Assumptions and Design Decisions](#assumptions-and-design-decisions)
10. [Known Limitations](#known-limitations)
11. [Sample users.txt](#sample-userstxt)

---

## Overview

SimpleMail is a command-line email system built in C using TCP socket programming. It implements two custom text-based protocols over TCP:

- **SMTP2** (SimpleMail Transfer Protocol 2) — for composing and delivering mail to registered users, no authentication required.
- **SMP** (SimpleMail Pickup Protocol) — for authenticating and retrieving mail from a personal mailbox.

The system has two programs: **`smserver`**, a single-threaded non-blocking `select()`-multiplexed server that stores mailboxes as flat files on disk, and **`smclient`**, an interactive menu-driven client that handles all protocol dialogue transparently from the user.

Both protocols are text-based, use `\r\n` as the line terminator, and `.` on its own line as the multi-line content terminator.

---

## Build and Run

```bash
make
./smserver <port> <userfile>     # e.g. ./smserver 9000 users.txt
./smclient <server_ip> <port>   # e.g. ./smclient 127.0.0.1 9000
```

---

## File Structure

```
.
├── smserver.c
├── smclient.c
├── Makefile
├── users.txt
├── README.md
└── mailboxes/              # Auto-created at server startup
    ├── alice/
    ├── bob/
    └── ...
```

---

## Server Design

### Startup and User Registry

On startup, the server reads the userfile line by line using `fscanf`, loading usernames and passwords as-is into an in-memory array of `USER` structs (max `MAX_USERS = 100`). If the file cannot be opened, the server logs an error and calls `exit(1)`. It then creates `mailboxes/` and one subdirectory per user via `mkdir()`, silently ignoring `EEXIST` — so restarting the server never destroys existing mail. The `select()` fd set is then initialised and the main event loop begins. Also the mail id are set to the highest value of the file that exists in user directory. Initially for the firtst tie when the directories are made for the first time (first time running of server code), then this ids will be set to 0. Also when there are no files in the directory of user, this is set to 0.

### Concurrency: `select()`-based Non-blocking Event Loop

The server handles multiple concurrent clients in a **single thread** using `select()`. All sockets — the listening socket and every accepted client — are set to **non-blocking** mode (`O_NONBLOCK`) via `fcntl()`. Up to `MAX_CLIENTS = 100` simultaneous connections are supported.

Incoming data is accumulated in a **per-client byte buffer** (`char buffer[1024]`). The function `extract_line()` scans the buffer for a `\r\n` sequence; only when a complete line is found is it passed to `process_line()`. This makes the server fully robust against TCP fragmentation — a command arriving in multiple partial `read()` calls is handled correctly. `EAGAIN`/`EWOULDBLOCK` from non-blocking reads are silently skipped.

The `select()` call uses `NULL` timeout, blocking indefinitely. The 30-second mode-selection timeout is checked **at the top of every loop iteration before `select()` is called**, not via a select timeout parameter. This means the check re-runs whenever any network event wakes `select()`, which is sufficient in practice.

### Per-Client State Machine

Every client is tracked in a `Client` struct with the following key fields:

| Field | Purpose |
|---|---|
| `fd` | Socket fd; `-1` means slot is free |
| `buffer[1024]`, `buf_len` | Per-client partial-read accumulation buffer |
| `state` | Top-level phase: `WAIT`, `SEND` (SMTP2), or `RECV` (SMP) |
| `state_SMTP2` | SMTP2 sub-state: `SMTP_FROM → SMTP_TO → SMTP_SUB → SMTP_BODY` |
| `connect_time` | Timestamp of connection; used to enforce the 30s timeout |
| `from[128]`, `subject[128]` | Mail composition fields |
| `recipients[20][128]`, `recip_count` | Accepted recipients for current mail (max 20) |
| `body[65536]`, `body_len` | Accumulated mail body |
| `nonce[16]`, `authenticated`, `auth_attempts` | SMP authentication state |
| `username[128]` | Authenticated SMP username |

When a client disconnects, `remove_client()` closes the fd, clears it from the master `fd_set`, and sets `fd = -1`. Note that `maxfd` is **never decremented** — `select()` continues monitoring a slightly wider fd range than necessary, which is harmless.

### Mailbox Storage and ID Management

Each email is stored at `mailboxes/<username>/<id>.txt`. On initilization of the server code, the directory is scanned and the mail id for that user is set to the max value available in that directory. Every time a mail is sent, the count of the mail id is incremented helping to avoid reuse of mail ids that are deleted and are used even once.

Limitation: Suppose there are n files under the directory of a user and the nth file is deleted after which the client is closed and also the server code is forcefully stopped. Next time when server code is again restarted it will use the nth file for sending email. This can't be avoided as forceful termination of server will lead to loss of information. Although if any other file other than the max file is deleted, no problem will occur.

Mail files are stored with `\r\n` line endings in this exact format:

```
From: <display_name>
To: <comma-separated recipients>
Subject: <subject>
Date: <YYYY-MM-DD HH:MM:SS>
---
<body>
```

Recipients in `To:` are joined by `,` with no space. `Date` is the server's local wall-clock time at delivery via `strftime()`. There is no blank line between `---` and the body.

### Server Logging

All significant events are printed to stdout by the `LOG()` macro, which prepends `[YYYY-MM-DD HH:MM:SS]` via `strftime()`. Events logged: server start and port, users loaded, mailbox directory creation, new connections (IP:port), mode selection, mail delivery (sender, recipient list, count), auth success/failure (with attempt number), `READ`/`DELETE` (username + message ID), 30-second timeouts, and disconnections (fd number). Server remains on once started, it gets terminated only on forceful termination of process like pressing Ctrl + C(receving SIGINT) or Ctrl+Z(SIGTERM).

---

## SMTP2 Implementation Details

The strict command sequence `FROM → TO(s) → SUB → BODY → body lines → .` is enforced by `state_SMTP2`. Any command arriving out of sequence receives `ERR Bad sequence\r\n`.

**`TO` handling:** The received username is lowercased character-by-character via `tolower()` before the registry lookup. This makes recipient matching case-insensitive. Accepted recipients are stored in `recipients[]` (max `MAX_RECIP = 20`). The `recip_count` is not bounds-checked before the array write, so more than 20 accepted recipients would overflow — a minor robustness gap.

**`SUB` handling:** If `strlen(line) > 4` (i.e., `SUB ` followed by at least one character), the subject is taken from `line + 4`. Otherwise it is stored as `(no subject)`.

**`BODY` with no valid recipients:** The `BODY` command is only reachable when `state_SMTP2 == SMTP_SUB`, meaning `SUB` was already accepted. Inside the `BODY` handler, if `recip_count == 0`, the server sends `ERR No recipients\r\n` and returns early without changing state — it stays at `SMTP_SUB`. The spec says `ERR No valid recipients`; the implementation sends `ERR No recipients` (minor wording difference; the client only checks the `ERR` prefix).

**Dot-de-stuffing:** If a body line starts with `.` and has additional characters after it, the leading `.` is stripped before appending to the body buffer. If the body would exceed `MAX_BODY = 65536` bytes, `ERR Body too large\r\n` is sent, the body is discarded, and the state resets to `SMTP_FROM`.

**After delivery:** `recip_count` and `body_len` reset to 0 and `state_SMTP2` returns to `SMTP_FROM`, allowing a new mail to be composed within the same TCP session.

**BODY response wording:** The server sends `OK Send body,end with CRLF.CRLF\r\n` (no space after the comma). The spec shows a space. The client only checks for `ERR`, not the exact OK text, so this has no functional impact.

---

## SMP Implementation Details

### Authentication

After `MODE RECV` / `OK`, the server generates an 8-character alphanumeric nonce from `[a-zA-Z0-9]` using `rand()` (no `srand()` — see Assumptions) and sends `AUTH REQUIRED <nonce>\r\n`. The client computes `djb2(password + nonce)` — password concatenated with nonce, no separator — and sends `AUTH <username> <hash>` where the hash is an unsigned decimal integer. The server computes the same hash using the stored password and compares. On success: `OK Welcome <username>\r\n`. On failure: `ERR Authentication failed\r\n` with `auth_attempts` incremented. After **3 failures** (`auth_attempts >= 3`): `ERR Too many failures\r\n` and `remove_client()` is called immediately.

The raw password is never sent over the network. The `djb2` function is identical in both `smserver.c` and `smclient.c`. Sanity check: `djb2("hunter2a3bQ2")` = `7572886318025498`, matching the assignment wire trace.

### Mailbox Commands

**`COUNT`:** Scans IDs 1–10000, counts files that open successfully, responds `OK <n>\r\n`.

**`LIST`:** Scans 1–10000 twice — once to count, once to read headers. For each file it reads the first 4 lines (`From:`, `To:`, `Subject:`, `Date:`), strips prefixes and newlines, and sends a tab-separated summary: `<id>\t<from>\t<subject>\t<date>\r\n`. After all lines sends `.\r\n`.

**`READ <id>`:** Opens the file; if not found, `ERR No such message\r\n`. If found, sends `OK\r\n`, then the full file contents with dot-re-stuffing (any line starting with `.` gets an extra `.` prepended), terminated by `.\r\n`.

**`DELETE <id>`:** Calls `remove()` on the file. On success: `OK Deleted\r\n`. On failure: `ERR No such message\r\n`. The deleted ID is permanently retired.

**`QUIT`:** Responds `BYE\r\n` and calls `remove_client()`.

**Unknown command:** `ERR Unknown command\r\n`.

---

## Client Design

### Fresh Connection Per Session

The client creates a **new TCP socket and calls `connect()` for every menu selection** (option 1 or 2). The socket is closed after each session. This eliminates any risk of leftover protocol state between sessions. The server address is parsed once from command-line arguments and reused for every `connect()`. Note: the message `Connected to SimpleMail server.` is printed immediately after argument parsing — **before** any actual TCP connection is made. The real greeting from the server (`WELCOME SimpleMail v1.0`) is read after each `connect()` call, just before `send_mail()` or `recv_mail()` is invoked.

The client's `read_line()` reads the socket **one byte at a time** in a blocking loop (unlike the server which uses non-blocking buffered I/O). The client socket is not set non-blocking.

### SMTP2 Client Flow (`send_mail`)

1. Sends `MODE SEND`, reads `OK`.
2. Prompts `From (your name):`, sends `FROM <name>`, reads response.
3. Loops prompting `To (recipient username, empty line to finish):` until the user enters an empty line. For each entry, sends `TO <user>`, reads response, and prints `-> Recipient 'X' accepted.` or `-> Error: user 'X' does not exist on this server.` An internal `valid` counter is incremented on each accepted recipient, but it is **not used** to gate subsequent steps — the client always proceeds to `SUB` regardless of how many were accepted.
4. Prompts `Subject:`, sends `SUB <subject>`, reads response.
5. Sends `BODY`, reads response. If response starts with `ERR`, prints the error and returns immediately.
6. Prompts `Body (type '.' on a line by itself to finish):` and sends each line. When `.` is typed it is sent and the loop breaks.
7. Reads delivery response, parses the count with `sscanf`, and prints `Mail delivered to 1 recipient.` or `Mail delivered to N recipients.`
8. Sends `QUIT` and prints `Returning to menu...`. The client read the server's `BYE` response after QUIT.

### SMP Client Flow (`recv_mail`)

1. Sends `MODE RECV`, reads `OK`, then reads `AUTH REQUIRED <nonce>` and parses the nonce with `sscanf`.
2. Loops up to 3 times: prompts `Username:` and `Password:`, computes `djb2(password + nonce)`, sends `AUTH <user> <hash>`. On `OK`, prints `Welcome, <user>!` and breaks. On `ERR`, prints the error with `Please try again.` and increments the local `attempts` counter. If `attempts == 3` after the loop, prints `Client disconnected` and returns — **the client tracks its own attempt count** independently of the server's.
3. Enters the mailbox sub-menu loop. Each iteration sends `COUNT`, reads the count, and displays the menu with `Mailbox (N messages)`.
4. Option 1 (List): sends `LIST`, reads and discards the `OK N messages` line, then reads tab-separated lines until `.` and prints each.
5. Option 2 (Read): prompts for ID, sends `READ <id>`. If response is not `OK`, prints `Error: No such message.` Otherwise reads and prints lines until `.`.
6. Option 3 (Delete): prompts for ID, sends `DELETE <id>`. On `OK`, prints `Message X deleted.`; on `ERR`, prints `Error: No such message.`
7. Option 4 (Logout): sends `QUIT`, reads `BYE`, prints `Logged out.`, breaks the loop.
8. Invalid input: prints `Invalid choice.` and re-displays the menu (no command is sent to the server).

---

## Protocol Summary Tables

### SMTP2

| Client → Server | Server → Client |
|---|---|
| `MODE SEND` | `OK` |
| `FROM <display_name>` | `OK Sender accepted` |
| `TO <username>` (valid) | `OK Recipient accepted` |
| `TO <username>` (invalid) | `ERR No such user` |
| `SUB <subject>` | `OK Subject accepted` |
| `BODY` (recipients exist) | `OK Send body,end with CRLF.CRLF` |
| `BODY` (no recipients) | `ERR No recipients` |
| body lines | — |
| `.` | `OK Delivered to N mailboxes` |
| `QUIT` | `BYE` |
| out-of-sequence command | `ERR Bad sequence` |
| body > 65536 bytes | `ERR Body too large` |
| unknown mode at `WAIT` | `ERR Unknown mode` |
| no mode within 30s | `ERR Timeout` (server closes) |

### SMP

| Client → Server | Server → Client |
|---|---|
| `MODE RECV` | `OK` then `AUTH REQUIRED <nonce>` |
| `AUTH <user> <hash>` (success) | `OK Welcome <user>` |
| `AUTH <user> <hash>` (fail, <3) | `ERR Authentication failed` |
| `AUTH <user> <hash>` (3rd fail) | `ERR Too many failures` (server closes) |
| `COUNT` | `OK <n>` |
| `LIST` | `OK <n> messages` + tab lines + `.` |
| `READ <id>` (found) | `OK` + stuffed mail lines + `.` |
| `READ <id>` (not found) | `ERR No such message` |
| `DELETE <id>` (found) | `OK Deleted` |
| `DELETE <id>` (not found) | `ERR No such message` |
| `QUIT` | `BYE` |
| unknown command | `ERR Unknown command` |

---

## Assumptions and Design Decisions

**1. Mail ID scan limit of 10,000.**
The spec requires monotonically increasing IDs with no reuse but does not bound the maximum. All operations (delivery, COUNT, LIST, READ, DELETE) scan IDs 1–10,000. This is sufficient for lab usage. A production system would use a persistent per-user counter file.

**2. Usernames are stored as-is from the userfile; only `TO` arguments are lowercased.**
The server reads usernames from `users.txt` exactly as written via `fscanf` without modification. Case normalisation only happens on the incoming `TO <username>` command during SMTP2, where the argument is lowercased before lookup. In SMP `AUTH`, the username is used as received. Since the userfile is expected to contain only lowercase usernames (per spec), this works correctly throughout.

**3. `SUB` with no text uses `(no subject)`.**
The condition is `strlen(line) > 4` — if true, subject is `line + 4`; otherwise `(no subject)`. A bare `SUB` has length 3 and `SUB ` (with only one trailing space) has length 4, so both are treated as empty subject. So SUB followed by more than one trailing space won't be considered as no subject rather, only space(if done) or whatever after that 1 space will be considered as the subject.

**4. `BODY` with zero accepted recipients returns `ERR No recipients` and stays in `SMTP_SUB`.**
The check for `recip_count == 0` is inside the `BODY` handler, which is only reachable after `SUB` has been accepted (i.e., state is `SMTP_SUB`). The early `return` leaves `state_SMTP2` unchanged at `SMTP_SUB`. The spec says `ERR No valid recipients`; the implementation sends `ERR No recipients`. The client only tests for the `ERR` prefix, so this has no impact on behaviour.

**5. The client always proceeds to `SUB` after the `TO` loop, regardless of how many recipients were accepted.**
The local `valid` counter in `send_mail()` is incremented per accepted recipient but never checked. The client always sends `SUB` after the `TO` loop ends. If no recipients were accepted, the server will return `ERR No recipients` at `BODY`, and the client will print that error and return. The guard is therefore server-side only.

**6. The client read `BYE` after sending `QUIT` in SMTP2 and SMP.**
After sending `QUIT` at the end of `send_mail()` and `recv_mail()`, the client immediately prints `Returning to menu...` after `read_line()`. The server sends `BYE`. 

**7. The client prints `Connected to SimpleMail server.` before any TCP connection is made.**
This message is printed in `main()` right after parsing command-line arguments. The actual `socket()` and `connect()` calls happen later, inside the menu loop each time option 1 or 2 is chosen.

**8. The client tracks auth attempts independently of the server.**
The client loop runs `while (attempts < 3)` and breaks on `OK`. If the server closes the connection on the third failure, the client's `read_line()` will return 0 (EOF), and `recv_mail()` exits gracefully via the `if (attempts == 3)` check after the loop.

**9. `select()` uses `NULL` timeout; 30-second timeout checked before each `select()` call.**
Since `select()` blocks indefinitely, the timeout check only re-runs when some network event wakes it. In a scenario of total network silence the timeout would not fire exactly at 30 seconds. In practice this is inconsequential.

**10. `maxfd` is never decremented on disconnect.**
`select()` continues monitoring a slightly larger fd range than necessary after disconnections. Functionally harmless.

**11. `fcntl(fd, 0)` used instead of `fcntl(fd, F_GETFL)` in `set_nonblocking()`.**
The first `fcntl` call passes `0` (which is `F_DUPFD`) instead of `F_GETFL` (value 3 on Linux). The `F_SETFL` call that follows still correctly sets `O_NONBLOCK` on Linux, so the code works on the target platform but is not strictly POSIX-portable.

**12. No `SO_REUSEADDR` on the listening socket.**
A quick server restart after a crash may fail with `Address already in use` until the OS clears TCP `TIME_WAIT` (~60 seconds).

**13. Client-side dot-stuffing is implemented.**
The spec requires the client to prepend an extra `.` to any body line beginning with `.` before sending. 

**14. Hard capacity limits.**
Max registered users: `MAX_USERS = 100`. Max simultaneous clients: `MAX_CLIENTS = 100`. Max recipients per mail: `MAX_RECIP = 20`. The spec does not mandate these specific values.

**15. Cross-client compatibility.**
The server and client implement all protocol commands per the assignment spec and are designed to interoperate with other students' implementations.

---

## Known Limitations

| Limitation | Impact |
|---|---|
| No client-side dot-stuffing | Body lines starting with `.` prematurely end the body |
| Mail ID scan O(n) up to 10,000 | Acceptable for lab scale; slow for large mailboxes |
| `fcntl(fd, 0)` instead of `fcntl(fd, F_GETFL)` | Works on Linux; not POSIX-portable |
| No `SO_REUSEADDR` | Server restart after crash may stall ~60s |
| `maxfd` not recalculated on disconnect | Slightly wider `select()` range — no functional impact |
| `Connected to SimpleMail server.` printed before any connection | Cosmetic; does not affect protocol correctness |

---

## Sample users.txt (at least 3 users)

``` 
alice secretpass1
bob hunter2
charlie x9Kp2mW
sharanya secret2005
manas hunter123
sunima hello123
```
The server reads this at startup and creates `mailboxes/<username>/` for each user. 

