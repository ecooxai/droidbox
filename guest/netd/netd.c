/* Preloaded into netd when the host is an Android phone.
 *
 * The host's netd has attached its programs to the root of all cgroups and allows none below them, so the guest's
 * cannot attach its own and would end itself. It is told that it worked. What is missing then in the guest: data
 * use per app and firewall rules per app.
 *
 * It also opens internet sockets for apps; see guest/inet. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/bpf.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include "droidbox_inet.h"

#define FIRST_APP 10000
#define INTERNET 3003 /* the group of apps with that permission */

__attribute__((visibility("default"))) long syscall(long number, ...) {
    static long (*real)(long, ...);
    long a[6];
    va_list v;
    va_start(v, number);
    for (int i = 0; i < 6; i++) a[i] = va_arg(v, long);
    va_end(v);
    if (!real) real = (long (*)(long, ...))dlsym(RTLD_NEXT, "syscall");
    long r = real(number, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (number != SYS_bpf) return r;
    union bpf_attr *b = (union bpf_attr *)a[1];
    if (a[0] == BPF_PROG_ATTACH && r < 0 && errno == EPERM) return 0;
    if (a[0] == BPF_PROG_QUERY && r == 0 && b->query.prog_cnt == 0 && b->query.prog_ids) {
        *(__u32 *)(unsigned long)b->query.prog_ids = 1;
        b->query.prog_cnt = 1;
    }
    return r;
}

/* The resolver gives its sockets to the app that asks for a name; the phone would then drop the packets. */
__attribute__((visibility("default"))) int fchown(int fd, uid_t uid, gid_t gid) {
    static int (*real)(int, uid_t, gid_t);
    struct stat s;
    if (!real) real = (int (*)(int, uid_t, gid_t))dlsym(RTLD_NEXT, "fchown");
    if (uid != (uid_t)-1 && uid % 100000 >= FIRST_APP && !fstat(fd, &s) && S_ISSOCK(s.st_mode)) uid = 0;
    return real(fd, uid, gid);
}

static int may_use_internet(int s) {
    struct ucred c;
    socklen_t n = sizeof(c);
    gid_t groups[256];
    if (getsockopt(s, SOL_SOCKET, SO_PEERCRED, &c, &n)) return 0;
    if (c.uid % 100000 < FIRST_APP) return 1;
    n = sizeof(groups);
    if (getsockopt(s, SOL_SOCKET, SO_PEERGROUPS, groups, &n)) return 0;
    for (size_t i = 0; i < n / sizeof(gid_t); i++) if (groups[i] == INTERNET) return 1;
    return 0;
}

static void serve(int s) {
    struct dbx_inet q;
    struct dbx_inet_answer r = {0};
    union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } u;
    struct iovec io = {&q, sizeof(q)};
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf)};
    int fd = -1;
    if (recvmsg(s, &m, MSG_CMSG_CLOEXEC) != (ssize_t)sizeof(q)) return;
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(h), sizeof(int));
    int kind = q.type & ~(SOCK_CLOEXEC | SOCK_NONBLOCK), domain = 0;
    if (!may_use_internet(s)) r.error = EPERM;
    else if (!q.open) { /* only what the app has already */
        socklen_t n = sizeof(domain);
        if (fd < 0 || getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &n) || (domain != AF_INET && domain != AF_INET6)) r.error = EINVAL;
        else if (fchown(fd, 0, -1)) r.error = errno;
    } else if ((q.domain != AF_INET && q.domain != AF_INET6) || (kind != SOCK_STREAM && kind != SOCK_DGRAM)) r.error = EPERM;
    else {
        if (fd >= 0) close(fd);
        fd = socket(q.domain, q.type | SOCK_CLOEXEC, q.protocol);
        if (fd < 0) r.error = errno;
    }
    io = (struct iovec){&r, sizeof(r)};
    m = (struct msghdr){.msg_iov = &io, .msg_iovlen = 1};
    if (q.open && !r.error) {
        m.msg_control = u.buf;
        m.msg_controllen = sizeof(u.buf);
        h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &fd, sizeof(int));
    }
    sendmsg(s, &m, MSG_NOSIGNAL);
    if (fd >= 0) close(fd);
}
static void *inet_thread(void *arg) {
    int l = (int)(intptr_t)arg;
    for (;;) {
        int s = accept4(l, NULL, NULL, SOCK_CLOEXEC);
        if (s < 0) { usleep(10000); continue; }
        struct timeval t = {1, 0}; /* one that says nothing does not hold up the others for long */
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
        serve(s);
        close(s);
    }
    return NULL;
}
__attribute__((constructor)) static void start(void) {
    const char *fd = getenv("ANDROID_SOCKET_" DBX_INET_NAME); /* from init, see scripts/android_root.py */
    pthread_t t;
    if (!fd || getpid() != gettid()) return;
    int l = atoi(fd);
    unsetenv("LD_PRELOAD"); /* not for the programs that netd starts */
    unsetenv("ANDROID_SOCKET_" DBX_INET_NAME);
    fcntl(l, F_SETFD, FD_CLOEXEC);
    if (!listen(l, 64) && !pthread_create(&t, NULL, inet_thread, (void *)(intptr_t)l)) pthread_detach(t);
}
