#define LOG_TAG "gralloc.droidbox"
#define _GNU_SOURCE
#include "gpu.h"

#include <android/log.h>
#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "droidbox_gpu.h"

#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_sock = -1;
static pid_t g_pid; /* a forked child must not talk on its parent's connection */

static int connect_locked(void) {
    if (g_sock >= 0 && g_pid == getpid()) return 0;
    if (g_sock >= 0) close(g_sock);
    g_sock = -1;
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) return -errno;
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = "/dev/droidbox/" DBX_GPU_SOCKET};
    if (connect(s, (struct sockaddr *)&a, sizeof(a))) {
        int e = errno;
        close(s);
        return -e;
    }
    g_sock = s;
    g_pid = getpid();
    return 0;
}

/* One request and its reply. out_fd is NULL when no fd is expected. */
static int call(struct dbx_gpu_request *q, const int *fds, int nfds, struct dbx_gpu_reply *r, int *out_fd) {
    union { char buf[CMSG_SPACE(2 * sizeof(int))]; struct cmsghdr align; } u;
    memset(&u, 0, sizeof(u));
    q->magic = DBX_GPU_MAGIC;
    struct iovec io = {q, sizeof(*q)};
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1};
    if (nfds) {
        m.msg_control = u.buf;
        m.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(nfds * sizeof(int));
        memcpy(CMSG_DATA(h), fds, nfds * sizeof(int));
    }
    pthread_mutex_lock(&g_lock);
    int e = connect_locked();
    if (!e) {
        ssize_t n = TEMP_FAILURE_RETRY(sendmsg(g_sock, &m, MSG_NOSIGNAL));
        if (n == (ssize_t)sizeof(*q)) {
            struct iovec ri = {r, sizeof(*r)};
            memset(&u, 0, sizeof(u));
            struct msghdr rm = {.msg_iov = &ri, .msg_iovlen = 1, .msg_control = u.buf,
                                .msg_controllen = sizeof(u.buf)};
            n = TEMP_FAILURE_RETRY(recvmsg(g_sock, &rm, MSG_CMSG_CLOEXEC));
            if (n != (ssize_t)sizeof(*r)) e = -EPIPE;
            struct cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&rm) : NULL;
            int fd = -1;
            if (h && h->cmsg_type == SCM_RIGHTS && h->cmsg_len == CMSG_LEN(sizeof(int)))
                memcpy(&fd, CMSG_DATA(h), sizeof(int));
            if (out_fd) *out_fd = fd;
            else if (fd >= 0) close(fd);
        } else {
            e = -EPIPE;
        }
        if (e) {
            close(g_sock);
            g_sock = -1;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return e;
}

static struct dbx_gpu_request describe(const struct dbx_buffer *b, uint32_t op) {
    return (struct dbx_gpu_request){
        .op = op, .id = b->remote_id, .width = b->width, .height = b->height, .format = b->real_format,
        .stride = b->stride, .size = b->size, .vram_size = dbx_buffer_vram_size(b), .vram_type = b->vram_type,
    };
}

int gpu_alloc(struct dbx_buffer *b) {
    struct dbx_gpu_request q = describe(b, DBX_GPU_ALLOC);
    struct dbx_gpu_reply r;
    int fd = -1;
    int e = call(&q, NULL, 0, &r, &fd);
    if (e || r.status != DBX_GPU_OK || fd < 0 || !r.vram_size) {
        ALOGE("no GPU image for %dx%d format %d: %s, fd %d, %llu bytes", b->width, b->height, b->real_format,
              e ? strerror(-e) : r.status != DBX_GPU_OK ? "refused by the host" : "bad reply", fd, (unsigned long long)r.vram_size);
        if (fd >= 0) close(fd);
        return e ? e : -ENOMEM;
    }
    b->vram_fd = fd;
    b->vram_size_lo = (int)(uint32_t)r.vram_size;
    b->vram_size_hi = (int)(uint32_t)(r.vram_size >> 32);
    b->vram_type = (int)r.vram_type;
    return 0;
}

int gpu_copy(struct dbx_buffer *b, int to_vram) {
    int e = 0;
    struct dbx_gpu_reply r = {0};
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!b->remote_id) {
            struct dbx_gpu_request q = describe(b, DBX_GPU_REGISTER);
            int fds[2] = {b->fd, b->vram_fd};
            e = call(&q, fds, 2, &r, NULL);
            if (e) continue; /* the service may have been restarted */
            if (r.status != DBX_GPU_OK) break;
            b->remote_id = (int)r.id;
        }
        struct dbx_gpu_request q = describe(b, to_vram ? DBX_GPU_WRITE : DBX_GPU_READ);
        e = call(&q, NULL, 0, &r, NULL);
        if (!e && r.status == DBX_GPU_OK) return 0;
        b->remote_id = 0;
        if (!e && r.status != DBX_GPU_UNKNOWN_ID) break;
    }
    ALOGE("copy %s the GPU failed: %s", to_vram ? "to" : "from", e ? strerror(-e) : "refused by the host");
    return e ? e : -EIO;
}

void gpu_forget(struct dbx_buffer *b) {
    if (!b->remote_id) return;
    struct dbx_gpu_request q = describe(b, DBX_GPU_UNREGISTER);
    struct dbx_gpu_reply r;
    call(&q, NULL, 0, &r, NULL);
    b->remote_id = 0;
}
