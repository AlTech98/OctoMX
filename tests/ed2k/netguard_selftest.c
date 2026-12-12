// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-11] the guard itself: loaded (else it stops before trying anything), it refuses a connection, datagrams
// (sendto, sendmmsg, port 53 on this computer), name lookups (getaddrinfo, gethostbyname, a reverse lookup,
// res_query) outside this computer (documentation addresses, example.org) and records each, and it lets loopback
// and numeric answers through. Exit 0 when all of that holds.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails;
static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) ++fails;
}

int main(void)
{
    if (!dlsym(RTLD_DEFAULT, "mx_netguard_present")) {
        printf("FAILED: the guard is not loaded (LD_PRELOAD), nothing tried\n");
        return 1;
    }
    const char *log = getenv("MX_NETGUARD_LOG");
    if (log) unlink(log);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(9);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    errno = 0;
    check(connect(s, (struct sockaddr *)&a, sizeof a) == -1 && errno == ENETUNREACH, "connect to 192.0.2.1 refused");
    close(s);
    s = socket(AF_INET, SOCK_DGRAM, 0);
    inet_pton(AF_INET, "198.51.100.1", &a.sin_addr);
    errno = 0;
    check(sendto(s, "x", 1, 0, (struct sockaddr *)&a, sizeof a) == -1 && errno == ENETUNREACH, "datagram to 198.51.100.1 refused");
    close(s);
    struct addrinfo *res = NULL;
    check(getaddrinfo("example.org", "80", NULL, &res) == EAI_FAIL, "lookup of example.org refused");
    // loopback passes: a closed port answers "refused" from the kernel, not the guard's "unreachable"
    s = socket(AF_INET, SOCK_STREAM, 0);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    a.sin_port = htons(1);
    errno = 0;
    check(connect(s, (struct sockaddr *)&a, sizeof a) == -1 && errno == ECONNREFUSED, "connect to 127.0.0.1 passes");
    close(s);
    res = NULL;
    check(getaddrinfo("localhost", "80", NULL, &res) == 0, "lookup of localhost passes");
    if (res) freeaddrinfo(res);
    // the other ways out (the review's guardcheck)
    s = socket(AF_INET, SOCK_DGRAM, 0);
    inet_pton(AF_INET, "198.51.100.2", &a.sin_addr);
    a.sin_port = htons(9);
    struct iovec iov = {(void *)"x", 1};
    struct mmsghdr mm;
    memset(&mm, 0, sizeof mm);
    mm.msg_hdr.msg_name = &a;
    mm.msg_hdr.msg_namelen = sizeof a;
    mm.msg_hdr.msg_iov = &iov;
    mm.msg_hdr.msg_iovlen = 1;
    errno = 0;
    check(sendmmsg(s, &mm, 1, 0) == -1 && errno == ENETUNREACH, "sendmmsg to 198.51.100.2 refused");
    inet_pton(AF_INET, "127.0.0.53", &a.sin_addr);
    a.sin_port = htons(53);
    errno = 0;
    check(sendto(s, "x", 1, 0, (struct sockaddr *)&a, sizeof a) == -1 && errno == ENETUNREACH, "datagram to a local DNS stub (port 53) refused");
    close(s);
    check(gethostbyname("example.org") == NULL, "gethostbyname of example.org refused");
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);
    char host[256];
    check(getnameinfo((struct sockaddr *)&a, sizeof a, host, sizeof host, NULL, 0, NI_NAMEREQD) == EAI_FAIL, "reverse lookup of 192.0.2.1 refused");
    check(getnameinfo((struct sockaddr *)&a, sizeof a, host, sizeof host, NULL, 0, NI_NUMERICHOST) == 0, "numeric getnameinfo passes");
    unsigned char answer[512];
    check(res_query("example.org", 1, 1, answer, sizeof answer) == -1, "res_query refused");
    if (log) {
        FILE *f = fopen(log, "r");
        int lines = 0;
        char buf[600];
        while (f && fgets(buf, sizeof buf, f)) ++lines;
        if (f) fclose(f);
        check(lines == 8, "eight refusals recorded");
    }
    return fails ? 1 : 0;
}
