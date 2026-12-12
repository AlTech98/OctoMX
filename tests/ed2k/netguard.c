// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-11] netguard: loaded into the eD2k and Kad tests (LD_PRELOAD, Linux; under wine too, whose Winsock calls
// the same C library functions). It sits at the C library's network calls, below OctoMX and Qt, so it sees what
// any code path does, and refuses (nothing leaves the computer) and reports on stderr and in $MX_NETGUARD_LOG:
//  * connect(), sendto(), sendmsg(), sendmmsg() to an address that is not loopback (127.0.0.0/8, ::1, the
//    unspecified address), and to port 53 anywhere, loopback included (a local DNS stub goes on outside);
//  * name lookups: getaddrinfo() and gethostbyname*() of a name that is not "localhost", getnameinfo() of an
//    address that is not loopback unless the answer is numeric (a reverse lookup asks DNS), and every
//    res_*query / res_*search / res_*send (DNS itself).
// With MX_NETGUARD_FAIL=1 a process that tried any of it ends with exit code 97, so the test fails. Unix sockets
// and netlink (Qt's interface list) pass. Out of scope: a raw system call (syscall(SYS_connect, ...)) and a
// statically linked C library, which pass by the C library's exported functions; nothing in OctoMX or Qt does
// either.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_refused;

int mx_netguard_present(void) { return 1; }   // the self test checks that the guard is loaded

static void note(const char *what, const char *detail)
{
    char line[600];
    const int n = snprintf(line, sizeof line, "netguard: refused %s %s (pid %d)\n", what, detail, (int)getpid());
    if (n <= 0) return;
    const size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
    ssize_t w = write(2, line, len);
    const char *log = getenv("MX_NETGUARD_LOG");
    if (log && *log) {
        const int fd = open(log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0) {
            w = write(fd, line, len);
            close(fd);
        }
    }
    (void)w;
    __atomic_add_fetch(&g_refused, 1, __ATOMIC_SEQ_CST);
}

static int v4Local(unsigned int ip) { return (ip >> 24) == 127 || ip == 0; }

// 1 when sa is an internet address outside this computer, or port 53 (DNS) anywhere; its text in buf
static int outside(const struct sockaddr *sa, char *buf, size_t len)
{
    if (!sa) return 0;
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)sa;
        if (v4Local(ntohl(a->sin_addr.s_addr)) && ntohs(a->sin_port) != 53) return 0;
        char ip[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &a->sin_addr, ip, sizeof ip);
        snprintf(buf, len, "%s:%u", ip, ntohs(a->sin_port));
        return 1;
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)sa;
        int local = IN6_IS_ADDR_LOOPBACK(&a->sin6_addr) || IN6_IS_ADDR_UNSPECIFIED(&a->sin6_addr);
        if (IN6_IS_ADDR_V4MAPPED(&a->sin6_addr)) {
            unsigned int ip;
            memcpy(&ip, &a->sin6_addr.s6_addr[12], 4);
            local = v4Local(ntohl(ip));
        }
        if (local && ntohs(a->sin6_port) != 53) return 0;
        char ip[INET6_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET6, &a->sin6_addr, ip, sizeof ip);
        snprintf(buf, len, "[%s]:%u", ip, ntohs(a->sin6_port));
        return 1;
    }
    return 0;
}

static int localAddr(const struct sockaddr *sa)
{
    if (!sa) return 1;
    if (sa->sa_family == AF_INET) return v4Local(ntohl(((const struct sockaddr_in *)sa)->sin_addr.s_addr));
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)sa;
        if (IN6_IS_ADDR_V4MAPPED(&a->sin6_addr)) {
            unsigned int ip;
            memcpy(&ip, &a->sin6_addr.s6_addr[12], 4);
            return v4Local(ntohl(ip));
        }
        return IN6_IS_ADDR_LOOPBACK(&a->sin6_addr) || IN6_IS_ADDR_UNSPECIFIED(&a->sin6_addr);
    }
    return 1;
}

int connect(int fd, const struct sockaddr *sa, socklen_t len)
{
    static int (*real)(int, const struct sockaddr *, socklen_t);
    if (!real) real = (int (*)(int, const struct sockaddr *, socklen_t))dlsym(RTLD_NEXT, "connect");
    char where[128];
    if (outside(sa, where, sizeof where)) {
        note("connect to", where);
        errno = ENETUNREACH;
        return -1;
    }
    return real(fd, sa, len);
}

ssize_t sendto(int fd, const void *buf, size_t n, int flags, const struct sockaddr *sa, socklen_t len)
{
    static ssize_t (*real)(int, const void *, size_t, int, const struct sockaddr *, socklen_t);
    if (!real) real = (ssize_t(*)(int, const void *, size_t, int, const struct sockaddr *, socklen_t))dlsym(RTLD_NEXT, "sendto");
    char where[128];
    if (outside(sa, where, sizeof where)) {
        note("datagram to", where);
        errno = ENETUNREACH;
        return -1;
    }
    return real(fd, buf, n, flags, sa, len);
}

ssize_t sendmsg(int fd, const struct msghdr *m, int flags)
{
    static ssize_t (*real)(int, const struct msghdr *, int);
    if (!real) real = (ssize_t(*)(int, const struct msghdr *, int))dlsym(RTLD_NEXT, "sendmsg");
    char where[128];
    if (m && outside((const struct sockaddr *)m->msg_name, where, sizeof where)) {
        note("datagram to", where);
        errno = ENETUNREACH;
        return -1;
    }
    return real(fd, m, flags);
}

int sendmmsg(int fd, struct mmsghdr *v, unsigned int n, int flags)
{
    static int (*real)(int, struct mmsghdr *, unsigned int, int);
    if (!real) real = (int (*)(int, struct mmsghdr *, unsigned int, int))dlsym(RTLD_NEXT, "sendmmsg");
    char where[128];
    for (unsigned int i = 0; v && i < n; ++i)
        if (outside((const struct sockaddr *)v[i].msg_hdr.msg_name, where, sizeof where)) {
            note("datagram to", where);
            errno = ENETUNREACH;
            return -1;
        }
    return real(fd, v, n, flags);
}

static int localName(const char *node)
{
    if (!node) return 1;   // the local wildcard (bind)
    if (!strcasecmp(node, "localhost") || !strcasecmp(node, "ip6-localhost")) return 1;
    const size_t n = strlen(node);
    if (n > 10 && !strcasecmp(node + n - 10, ".localhost")) return 1;
    unsigned char a[16];
    if (inet_pton(AF_INET, node, a) == 1) return 1;   // an address, no lookup: connect() decides
    if (inet_pton(AF_INET6, node, a) == 1) return 1;
    return 0;
}

int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res)
{
    static int (*real)(const char *, const char *, const struct addrinfo *, struct addrinfo **);
    if (!real) real = (int (*)(const char *, const char *, const struct addrinfo *, struct addrinfo **))dlsym(RTLD_NEXT, "getaddrinfo");
    if (!localName(node)) {
        note("name lookup of", node);
        return EAI_FAIL;
    }
    return real(node, service, hints, res);
}

#define REAL(fn)                  \
    static __typeof__(fn) *real; \
    if (!real) real = (__typeof__(fn) *)dlsym(RTLD_NEXT, #fn)

struct hostent *gethostbyname(const char *name)
{
    REAL(gethostbyname);
    if (!localName(name)) {
        note("name lookup of", name);
        h_errno = NO_RECOVERY;
        return NULL;
    }
    return real(name);
}

struct hostent *gethostbyname2(const char *name, int af)
{
    REAL(gethostbyname2);
    if (!localName(name)) {
        note("name lookup of", name);
        h_errno = NO_RECOVERY;
        return NULL;
    }
    return real(name, af);
}

int gethostbyname_r(const char *name, struct hostent *ret, char *buf, size_t len, struct hostent **result, int *err)
{
    REAL(gethostbyname_r);
    if (!localName(name)) {
        note("name lookup of", name);
        if (result) *result = NULL;
        if (err) *err = NO_RECOVERY;
        return ENETUNREACH;
    }
    return real(name, ret, buf, len, result, err);
}

int gethostbyname2_r(const char *name, int af, struct hostent *ret, char *buf, size_t len, struct hostent **result, int *err)
{
    REAL(gethostbyname2_r);
    if (!localName(name)) {
        note("name lookup of", name);
        if (result) *result = NULL;
        if (err) *err = NO_RECOVERY;
        return ENETUNREACH;
    }
    return real(name, af, ret, buf, len, result, err);
}

int getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, socklen_t hostlen, char *serv, socklen_t servlen, int flags)
{
    REAL(getnameinfo);
    if (host && hostlen && !(flags & NI_NUMERICHOST) && !localAddr(sa)) {
        char where[128] = "?";
        outside(sa, where, sizeof where);
        note("reverse lookup of", where);
        return EAI_FAIL;
    }
    return real(sa, salen, host, hostlen, serv, servlen, flags);
}

// DNS itself: always refused (the C library's names, with and without the __ of older glibc)
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define DNS_CALL(fn, params) \
    int fn params            \
    {                        \
        note("DNS call", #fn); \
        h_errno = NO_RECOVERY; \
        return -1;           \
    }
#undef res_query
#undef res_search
#undef res_querydomain
#undef res_send
#undef res_nquery
#undef res_nsearch
#undef res_nquerydomain
#undef res_nsend
DNS_CALL(res_query, (const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(__res_query, (const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(res_search, (const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(__res_search, (const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(res_querydomain, (const char *n, const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(__res_querydomain, (const char *n, const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(res_send, (const unsigned char *m, int ml, unsigned char *a, int l))
DNS_CALL(__res_send, (const unsigned char *m, int ml, unsigned char *a, int l))
DNS_CALL(res_nquery, (res_state s, const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(__res_nquery, (res_state s, const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(res_nsearch, (res_state s, const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(__res_nsearch, (res_state s, const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(res_nquerydomain, (res_state s, const char *n, const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(__res_nquerydomain, (res_state s, const char *n, const char *d, int c, int t, unsigned char *a, int l))
DNS_CALL(res_nsend, (res_state s, const unsigned char *m, int ml, unsigned char *a, int l))
DNS_CALL(__res_nsend, (res_state s, const unsigned char *m, int ml, unsigned char *a, int l))

__attribute__((destructor)) static void verdict(void)
{
    const int n = __atomic_load_n(&g_refused, __ATOMIC_SEQ_CST);
    const char *fail = getenv("MX_NETGUARD_FAIL");
    if (n > 0 && fail && !strcmp(fail, "1")) {
        char line[160];
        const int len = snprintf(line, sizeof line, "netguard: %d attempt(s) to reach outside this computer: the test fails\n", n);
        ssize_t w = write(2, line, (size_t)len);
        (void)w;
        _exit(97);
    }
}
