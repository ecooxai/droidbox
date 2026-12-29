/* How programs of an Android phone's side get at the hardware buffer behind a token of the guest; see DBX_GPU_AHB. */
#pragma once
#include <android/hardware_buffer.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "droidbox_gpu.h"

/* SOCK keeps the connection to the service at PATH and starts as -1; one thread at a time. The caller owns the buffer. */
static inline AHardwareBuffer *dbx_ahb_of_token(int *sock, const char *path, int token) {
    for (int attempt = 0; attempt < 2; attempt++) {
        if (*sock < 0) {
            struct sockaddr_un a = {.sun_family = AF_UNIX};
            strncpy(a.sun_path, path, sizeof(a.sun_path) - 1);
            *sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
            if (*sock < 0) return NULL;
            if (connect(*sock, (struct sockaddr *)&a, sizeof(a))) goto again;
        }
        struct dbx_gpu_request q = {.magic = DBX_GPU_MAGIC, .op = DBX_GPU_AHB};
        struct dbx_gpu_reply r;
        union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } u;
        memset(&u, 0, sizeof(u));
        struct iovec io = {&q, sizeof(q)};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf)};
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &token, sizeof(int));
        AHardwareBuffer *b = NULL;
        ssize_t n;
        while ((n = sendmsg(*sock, &m, MSG_NOSIGNAL)) < 0 && errno == EINTR) {}
        if (n != (ssize_t)sizeof(q)) goto again;
        while ((n = recv(*sock, &r, sizeof(r), 0)) < 0 && errno == EINTR) {}
        if (n != (ssize_t)sizeof(r)) goto again;
        if (r.status != DBX_GPU_OK) return NULL;
        if (!AHardwareBuffer_recvHandleFromUnixSocket(*sock, &b)) return b;
again: /* the service may have been restarted */
        close(*sock);
        *sock = -1;
    }
    return NULL;
}
