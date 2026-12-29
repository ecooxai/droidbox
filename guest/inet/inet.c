/* Preloaded into zygote, and so in every app, when the host is an Android phone.
 *
 * The phone's kernel asks the phone's own rules about each socket, by the user it belongs to, and takes a guest app for
 * the phone's app with that number: without that app's permission there is no socket, or its packets are dropped.
 * Sockets of root are not held up. So netd opens them for the apps, if Android gave the app the internet permission. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "droidbox_inet.h"

#define EXPORT __attribute__((visibility("default")))
#define FIRST_APP 10000
#define FIRST_ISOLATED 90000 /* never have the permission, and may not even ask */

static int (*real_socket)(int, int, int);
static int (*real_accept4)(int, struct sockaddr *, socklen_t *, int);
__attribute__((constructor)) static void find(void) {
    real_socket = (int (*)(int, int, int))dlsym(RTLD_NEXT, "socket");
    real_accept4 = (int (*)(int, struct sockaddr *, socklen_t *, int))dlsym(RTLD_NEXT, "accept4");
}

static int is_app(void) {
    uid_t id = getuid() % 100000;
    return id >= FIRST_APP && id < FIRST_ISOLATED;
}

/* Returns the new socket (or 0 if one was sent), or -errno; -ENOTCONN if nobody is there to ask. */
static int ask(const struct dbx_inet *q, int send_fd) {
    int s = real_socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) return -ENOTCONN;
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = DBX_INET_SOCKET};
    struct dbx_inet_answer r = {ENOTCONN};
    union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } u;
    struct iovec io = {(void *)q, sizeof(*q)};
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1};
    int fd = -1;
    if (TEMP_FAILURE_RETRY(connect(s, (struct sockaddr *)&a, sizeof(a)))) goto out;
    if (send_fd >= 0) {
        m.msg_control = u.buf;
        m.msg_controllen = sizeof(u.buf);
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &send_fd, sizeof(int));
    }
    if (TEMP_FAILURE_RETRY(sendmsg(s, &m, MSG_NOSIGNAL)) != (ssize_t)sizeof(*q)) goto out;
    io = (struct iovec){&r, sizeof(r)};
    m = (struct msghdr){.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf)};
    if (TEMP_FAILURE_RETRY(recvmsg(s, &m, q->type & SOCK_CLOEXEC ? MSG_CMSG_CLOEXEC : 0)) != (ssize_t)sizeof(r)) {
        r.error = ENOTCONN;
        goto out;
    }
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(h), sizeof(int));
out:
    close(s);
    return r.error ? -r.error : q->open ? (fd >= 0 ? fd : -ENOTCONN) : 0;
}

EXPORT int socket(int domain, int type, int protocol) {
    if ((domain == AF_INET || domain == AF_INET6) && is_app()) {
        int saved = errno, fd = ask(&(struct dbx_inet){1, domain, type, protocol}, -1);
        errno = saved;
        if (fd >= 0) return fd;
        if (fd != -ENOTCONN) { errno = -fd; return -1; }
    }
    return real_socket(domain, type, protocol);
}

/* A connection that comes in belongs to who takes it, not to the socket it came to. */
EXPORT int accept4(int s, struct sockaddr *a, socklen_t *n, int flags) {
    int fd = real_accept4(s, a, n, flags), domain = 0;
    if (fd >= 0 && is_app()) {
        int saved = errno;
        socklen_t size = sizeof(domain);
        if (!getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &size) && (domain == AF_INET || domain == AF_INET6))
            ask(&(struct dbx_inet){.domain = domain}, fd);
        errno = saved;
    }
    return fd;
}
EXPORT int accept(int s, struct sockaddr *a, socklen_t *n) { return accept4(s, a, n, 0); }
