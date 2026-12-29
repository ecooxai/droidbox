/* Android's binder, for a phone whose real one is taken. Part of engine.c.
 *
 * Every guest process maps one shared file with the state of all of them, behind one lock. A process's receive buffer
 * is a file too: the sender writes straight into it, so data is copied once, as by the kernel's binder. The guest's
 * file descriptor is a datagram socket, which can be polled: a datagram in it means that there is work.
 * File descriptors in a transaction travel over a connection to the receiver's second socket.
 * A watcher process holds a connection from each process and cleans up after the ones that end. */
#include <linux/android/binder.h>
#include <linux/futex.h>
#include <poll.h>

typedef uint32_t u32;
typedef uint64_t u64;
enum { PROCS = 256, THREADS = 8192, NODES = 32768, REFS = 65536, TXNS = 8192, BUFS = 16384, WORKS = 65536, HASH = 16384, BUFFER = 4 << 20 };
enum { W_TXN = 1, W_CODE, W_NODE, W_DEAD, W_CLEARED };

/* Index 0 is "none" everywhere. A free entry's first word links to the next free one. */
struct list { u32 first, last; };
struct work { u32 next, type, arg, pad; u64 cookie; };
struct proc { u32 next, used, pid, uid, ctx, serial, max_threads, started, requested, signaled, threads, bufs, refs, nodes, desc; u64 at, size; struct list todo; };
struct thread { u32 next, tid, proc, stack, looper, waiting, seq; struct list todo; };
struct node { u32 next, used, proc, strong, weak, told_strong, told_weak, wait_strong, wait_weak, flags, queued, async_busy; u64 ptr, cookie; struct list async; };
struct ref { u32 next, used, proc, node, desc, strong, weak, death, by_desc, by_node; u64 cookie; };
struct txn { u32 next, from, from_proc, to_proc, to, from_parent, to_parent, code, flags, uid, pid, buf, node, reply, fds, dead, live; u64 id; };
struct buf { u32 next, off, size, data, offs, node, extra, async; };
struct state {
    u32 magic, lock, free[8], used[8], manager[3], serial, faults, fault_line;
    u64 id;
    u32 by_desc[HASH], by_node[HASH];
    struct proc procs[PROCS]; struct thread threads[THREADS]; struct node nodes[NODES]; struct ref refs[REFS];
    struct txn txns[TXNS]; struct buf bufs[BUFS]; struct work works[WORKS];
};
static struct state *S;
static char *g_peer[PROCS]; static u32 g_peer_serial[PROCS];
static struct { u32 pid, proc; int fd, files, watch; } g_open[4];
static struct { u64 id; int n, fd[64]; } g_got[16];
static u32 g_me, g_task; /* while the lock is held: our process and thread */
static unsigned long g_old_mask;

#define P(i) (&S->procs[i])
#define T(i) (&S->threads[i])
#define N(i) (&S->nodes[i])
#define R(i) (&S->refs[i])
#define X(i) (&S->txns[i])
#define B(i) (&S->bufs[i])
#define UP(v) (((v) + 7) & ~7ul)

static void lock(void) {
    unsigned long all = ~SYSBIT, old;
    CALL(rt_sigprocmask, SIG_BLOCK, &all, &old, 8);
    u32 tid = CALL(gettid), was = 0;
    if (!__atomic_compare_exchange_n(&S->lock, &was, tid, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        for (;;) { /* bit 31: somebody waits */
            u32 v = __atomic_load_n(&S->lock, __ATOMIC_RELAXED);
            if (!v) { if (__atomic_compare_exchange_n(&S->lock, &v, tid | 1u << 31, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break; continue; }
            if (!(v >> 31) && !__atomic_compare_exchange_n(&S->lock, &v, v | 1u << 31, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) continue;
            struct { long s, ns; } t = {1, 0};
            v |= 1u << 31;
            if (CALL(futex, &S->lock, FUTEX_WAIT, v, &t) == -ETIMEDOUT && CALL(tkill, v & 0x7fffffff, 0) == -ESRCH)
                __atomic_compare_exchange_n(&S->lock, &v, 0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED); /* killed while it held the lock */
        }
    g_old_mask = old;
}
static void unlock(void) {
    unsigned long old = g_old_mask;
    if (__atomic_exchange_n(&S->lock, 0, __ATOMIC_RELEASE) >> 31) CALL(futex, &S->lock, FUTEX_WAKE, 1);
    CALL(rt_sigprocmask, SIG_SETMASK, &old, 0, 8);
}

/* A new, cleared entry of a table */
static u32 take(int which, void *table, size_t size, u32 count) {
    u32 i = S->free[which];
    u32 *e;
    if (i) { e = (u32 *)((char *)table + i * size); S->free[which] = *e; }
    else { if (S->used[which] + 1 >= count) return 0; i = ++S->used[which]; e = (u32 *)((char *)table + i * size); }
    memset(e, 0, size);
    return i;
}
static void give(int which, void *table, size_t size, u32 i) {
    u32 *e = (u32 *)((char *)table + i * size);
    memset(e, 0, size);
    *e = S->free[which]; S->free[which] = i;
}
#define TAKE(k, table) take(k, S->table, sizeof(*S->table), NELEM(S->table))
#define GIVE(k, table, i) give(k, S->table, sizeof(*S->table), i)
enum { K_PROC, K_THREAD, K_NODE, K_REF, K_TXN, K_BUF, K_WORK };

static void push(struct list *l, u32 type, u32 arg, u64 cookie) {
    u32 w = TAKE(K_WORK, works);
    if (!w) die("binder:", "too much work");
    S->works[w].type = type; S->works[w].arg = arg; S->works[w].cookie = cookie;
    if (l->last) S->works[l->last].next = w; else l->first = w;
    l->last = w;
}
static struct work pop(struct list *l) {
    u32 w = l->first;
    struct work v = S->works[w];
    if (!(l->first = v.next)) l->last = 0;
    GIVE(K_WORK, works, w);
    return v;
}

static socklen_t socket_name(struct sockaddr_un *a, const char *kind, u32 n) {
    u32 h = 5381; /* one guest per root folder */
    for (const char *p = g_root; *p; p++) h = h * 33 + *p;
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    char *p = a->sun_path + 1;
    memcpy(p, "dbx.", 4); p = number(p + 4, h); *p++ = '.';
    while (*kind) *p++ = *kind++;
    p = number(p, n);
    return p - (char *)a;
}
static void wake_thread(u32 t) {
    T(t)->waiting = 0; T(t)->seq++;
    CALL(futex, &T(t)->seq, FUTEX_WAKE, 1);
}
static void signal_poll(u32 p) {
    struct sockaddr_un a;
    if (P(p)->signaled) return;
    P(p)->signaled = 1;
    socklen_t n = socket_name(&a, "p", P(p)->serial);
    int fd = CALL(socket, AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    CALL(sendto, fd, "w", 1, MSG_NOSIGNAL, &a, n);
    CALL(close, fd);
}
static void to_thread(u32 t, u32 type, u32 arg, u64 cookie) {
    push(&T(t)->todo, type, arg, cookie);
    if (t == g_task) return;
    wake_thread(t);
    if (!T(t)->waiting) signal_poll(T(t)->proc);
}
static void to_proc(u32 p, u32 type, u32 arg, u64 cookie) {
    push(&P(p)->todo, type, arg, cookie);
    for (u32 t = P(p)->threads; t; t = T(t)->next) if (T(t)->waiting == 2) { wake_thread(t); return; }
    signal_poll(p);
}

/* --- nodes (objects at their owner) and references (handles at the others) ---------------------------------- */

static void drop_txn_buffer(u32 p, u32 b);

static void check_node(u32 n) {
    struct node *o = N(n);
    if (o->queued) return;
    int strong = o->strong || o->wait_strong, weak = strong || o->weak || o->wait_weak;
    if (!o->proc) { if (!weak) GIVE(K_NODE, nodes, n); return; } /* its owner is gone */
    if (strong == (int)o->told_strong && weak == (int)o->told_weak && weak) return;
    o->queued = 1;
    if (o->proc == g_me && g_task) to_thread(g_task, W_NODE, n, 0); else to_proc(o->proc, W_NODE, n, 0);
}
static u32 node_of(u32 p, u64 ptr, u64 cookie, u32 flags, int make) {
    for (u32 n = P(p)->nodes; n; n = N(n)->next) if (N(n)->ptr == ptr) return n;
    if (!make) return 0;
    u32 n = TAKE(K_NODE, nodes);
    if (!n) return 0;
    *N(n) = (struct node){.next = P(p)->nodes, .used = 1, .proc = p, .ptr = ptr, .cookie = cookie, .flags = flags};
    P(p)->nodes = n;
    return n;
}
static u32 hash(u32 a, u32 b) { return (a * 2654435761u ^ b * 40503u ^ b >> 7) % HASH; }
static u32 ref_of(u32 p, u32 desc) {
    for (u32 r = S->by_desc[hash(p, desc)]; r; r = R(r)->by_desc) if (R(r)->proc == p && R(r)->desc == desc) return r;
    return 0;
}
static u32 ref_to(u32 p, u32 n) {
    u32 h = hash(p, n), r;
    for (r = S->by_node[h]; r; r = R(r)->by_node) if (R(r)->proc == p && R(r)->node == n) return r;
    int manager = n == S->manager[P(p)->ctx];
    if (!(r = TAKE(K_REF, refs))) return 0;
    u32 d = 0;
    if (!manager) { d = 1; while (ref_of(p, d)) d = d < P(p)->desc ? P(p)->desc : d + 1; P(p)->desc = d; }
    *R(r) = (struct ref){.next = P(p)->refs, .used = 1, .proc = p, .node = n, .desc = d, .by_node = S->by_node[h], .by_desc = S->by_desc[hash(p, d)]};
    P(p)->refs = S->by_node[h] = S->by_desc[hash(p, d)] = r;
    N(n)->weak++; /* a reference as such counts as weak */
    return r;
}
#define UNLINK(head, table, field, i) do { u32 *at_ = &(head); while (*at_ != (i)) at_ = &S->table[*at_].field; *at_ = S->table[i].field; } while (0)
static void ref_change(u32 r, int strong, int weak) {
    struct ref *o = R(r);
    u32 n = o->node, was = o->strong;
    o->strong += strong; o->weak += weak;
    N(n)->strong += !!o->strong - !!was;
    if (!o->strong && !o->weak) {
        UNLINK(P(o->proc)->refs, refs, next, r);
        UNLINK(S->by_desc[hash(o->proc, o->desc)], refs, by_desc, r);
        UNLINK(S->by_node[hash(o->proc, n)], refs, by_node, r);
        if (o->desc && o->desc < P(o->proc)->desc) P(o->proc)->desc = o->desc - 1;
        GIVE(K_REF, refs, r);
        N(n)->weak--;
    }
    check_node(n);
}

/* --- buffers -------------------------------------------------------------------------------------------------- */

static void buffer_path(char *out, u32 p) {
    size_t n = g_root_len;
    memcpy(out, g_root, n);
    memcpy(out + n, "/dev/.binder/", 13);
    number(out + n + 13, p);
}
static char *buffer_of(u32 p) {
    if (g_peer[p] && g_peer_serial[p] == P(p)->serial) return g_peer[p];
    char path[320];
    buffer_path(path, p);
    if (g_peer[p]) CALL(munmap, g_peer[p], BUFFER);
    g_peer[p] = NULL;
    int fd = CALL(openat, AT_FDCWD, path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return NULL;
    long m = CALL(mmap, 0, BUFFER, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CALL(close, fd);
    if (FAILED(m)) return NULL;
    g_peer_serial[p] = P(p)->serial;
    return g_peer[p] = (char *)m;
}
static u32 new_buffer(u32 p, u64 size) {
    u32 at = 0, *link = &P(p)->bufs;
    size = size ? UP(size) : 8;
    if (size > P(p)->size) return 0;
    while (*link && B(*link)->off - at < size) { at = B(*link)->off + B(*link)->size; link = &B(*link)->next; }
    if (at + size > P(p)->size) return 0;
    u32 b = TAKE(K_BUF, bufs);
    if (b) { B(b)->next = *link; B(b)->off = at; B(b)->size = size; *link = b; }
    return b;
}

static size_t object_size(u32 type) {
    switch (type) {
    case BINDER_TYPE_PTR: return sizeof(struct binder_buffer_object);
    case BINDER_TYPE_FDA: return sizeof(struct binder_fd_array_object);
    case BINDER_TYPE_FD: case BINDER_TYPE_BINDER: case BINDER_TYPE_WEAK_BINDER: case BINDER_TYPE_HANDLE: case BINDER_TYPE_WEAK_HANDLE:
        return sizeof(struct flat_binder_object);
    }
    return 0;
}
/* The I-th object in a buffer, or NULL */
static struct binder_object_header *object(char *m, struct buf *b, u32 i) {
    u64 o = ((u64 *)(m + b->off + UP(b->data)))[i];
    if (o > b->data || o % 4 || b->data - o < sizeof(struct binder_object_header)) return NULL;
    struct binder_object_header *h = (void *)(m + b->off + o);
    size_t n = object_size(h->type);
    return n && n <= b->data - o ? h : NULL;
}
/* Where in the buffer the file numbers of an array object are */
static u32 *fd_array(u32 p, char *m, struct buf *b, struct binder_fd_array_object *a) {
    if (a->parent >= b->offs / 8) return NULL;
    struct binder_buffer_object *o = (void *)object(m, b, a->parent);
    if (!o || o->hdr.type != BINDER_TYPE_PTR || a->num_fds > 64 || a->parent_offset > o->length || o->length - a->parent_offset < a->num_fds * 4) return NULL;
    return (u32 *)(m + (o->buffer - P(p)->at) + a->parent_offset);
}
/* The owner is done with a buffer (or never got it): let go of what is in it. COUNT objects were translated. */
static void drop_buffer(u32 p, u32 b, u32 count, int received) {
    struct buf *o = B(b);
    char *m = buffer_of(p);
    for (u32 i = 0; m && i < count; i++) {
        struct flat_binder_object *f = (void *)object(m, o, i);
        if (!f) break;
        u32 r;
        switch (f->hdr.type) {
        case BINDER_TYPE_HANDLE: if ((r = ref_of(p, f->handle)) && R(r)->strong) ref_change(r, -1, 0); break;
        case BINDER_TYPE_WEAK_HANDLE: if ((r = ref_of(p, f->handle)) && R(r)->weak) ref_change(r, 0, -1); break;
        case BINDER_TYPE_BINDER: if ((r = node_of(p, f->binder, 0, 0, 0)) && N(r)->strong) { N(r)->strong--; check_node(r); } break;
        case BINDER_TYPE_WEAK_BINDER: if ((r = node_of(p, f->binder, 0, 0, 0)) && N(r)->weak) { N(r)->weak--; check_node(r); } break;
        case BINDER_TYPE_FDA: {
            struct binder_fd_array_object *a = (void *)f;
            u32 *v = received && p == g_me ? fd_array(p, m, o, a) : NULL;
            for (u32 k = 0; v && k < a->num_fds; k++) CALL(close, v[k]);
        }
        }
    }
    UNLINK(P(p)->bufs, bufs, next, b);
    GIVE(K_BUF, bufs, b);
}
static void drop_txn_buffer(u32 p, u32 b) {
    u32 n = B(b)->node, async = B(b)->async;
    drop_buffer(p, b, B(b)->offs / 8, 1);
    if (!n) return;
    N(n)->strong--; /* the call held it */
    if (!async) { check_node(n); return; }
    if (N(n)->async.first) { struct work w = pop(&N(n)->async); to_proc(p, W_TXN, w.arg, 0); } else N(n)->async_busy = 0;
    check_node(n);
}

/* --- file descriptors ---------------------------------------------------------------------------------------- */

static int send_files(u32 p, u64 id, int *fd, int n) {
    struct sockaddr_un a;
    socklen_t l = socket_name(&a, "f", P(p)->serial);
    int s = CALL(socket, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    long r = CALL(connect, s, &a, l);
    struct { struct cmsghdr h; int fd[64]; } c = {.h = {.cmsg_len = sizeof(struct cmsghdr) + 4 * n, .cmsg_level = SOL_SOCKET, .cmsg_type = SCM_RIGHTS}};
    memcpy(c.fd, fd, 4 * n);
    struct iovec v = {&id, 8};
    struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(struct cmsghdr) + UP(4 * n)};
    if (!r) r = CALL(sendmsg, s, &m, MSG_NOSIGNAL);
    CALL(close, s);
    return r < 0 ? r : 0;
}
/* Takes the descriptors of transaction ID; those of others that came first are kept */
static int get_files(int files, u64 id, int *fd) {
    for (;;) {
        size_t i, spare = NELEM(g_got);
        for (i = 0; i < NELEM(g_got); i++) {
            if (!g_got[i].id) spare = i;
            else if (g_got[i].id == id) { memcpy(fd, g_got[i].fd, 4 * g_got[i].n); g_got[i].id = 0; return g_got[i].n; }
        }
        if (spare == NELEM(g_got)) return -1;
        int s = CALL(accept4, files, 0, 0, SOCK_CLOEXEC);
        if (s < 0) return -1;
        struct { struct cmsghdr h; int fd[64]; } c;
        u64 got = 0;
        struct iovec v = {&got, 8};
        struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c)};
        long r = CALL(recvmsg, s, &m, MSG_CMSG_CLOEXEC);
        CALL(close, s);
        if (r != 8 || m.msg_controllen < sizeof(struct cmsghdr)) continue;
        g_got[spare].n = (c.h.cmsg_len - sizeof(struct cmsghdr)) / 4;
        memcpy(g_got[spare].fd, c.fd, 4 * g_got[spare].n);
        g_got[spare].id = got;
    }
}

/* --- transactions -------------------------------------------------------------------------------------------- */

static void free_txn_at(u32 x, int line) {
    if (!X(x)->live) { /* must not happen; say where */
        char m[24];
        number(m, line);
        CALL(write, 2, "binder: freed twice, line ", 26); CALL(write, 2, m, len(m)); CALL(write, 2, "\n", 1);
        S->faults++; S->fault_line = line;
        return;
    }
    GIVE(K_TXN, txns, x);
}
#define free_txn(x) free_txn_at(x, __LINE__)

/* The one who waits for the answer to X gets an error instead */
static void fail(u32 x, u32 code) {
    u32 t = X(x)->from;
    if (t && T(t)->stack != x) { X(x)->dead = code; X(x)->to = 0; return; } /* busy with a call back: told after that */
    if (t) { T(t)->stack = X(x)->from_parent; to_thread(t, W_CODE, code, 0); }
    free_txn(x);
}
static void tell_failed(void) {
    for (u32 x; (x = T(g_task)->stack) && X(x)->dead; free_txn(x)) { T(g_task)->stack = X(x)->from_parent; push(&T(g_task)->todo, W_CODE, X(x)->dead, 0); }
}

/* Changes the objects in new buffer B of process P from what they are for us to what they are for it.
 * Returns how many are done, or a negative number after undoing. */
static int translate_objects(u32 p, u32 b, const struct binder_transaction_data *d, u32 extra_at, int *fd, int *fds) {
    struct buf *o = B(b);
    char *m = buffer_of(p);
    u32 count = o->offs / 8, i, n, r;
    for (i = 0; i < count; i++) {
        struct flat_binder_object *f = (void *)object(m, o, i);
        if (!f) goto bad;
        int weak = f->hdr.type == BINDER_TYPE_WEAK_BINDER || f->hdr.type == BINDER_TYPE_WEAK_HANDLE;
        switch (f->hdr.type) {
        case BINDER_TYPE_BINDER: case BINDER_TYPE_WEAK_BINDER:
            if (!(n = node_of(g_me, f->binder, f->cookie, f->flags, 1)) || !(r = ref_to(p, n))) goto bad;
            f->hdr.type = weak ? BINDER_TYPE_WEAK_HANDLE : BINDER_TYPE_HANDLE;
            f->binder = 0; f->cookie = 0; f->handle = R(r)->desc;
            ref_change(r, !weak, weak);
            break;
        case BINDER_TYPE_HANDLE: case BINDER_TYPE_WEAK_HANDLE:
            if (!(r = ref_of(g_me, f->handle))) goto bad;
            n = R(r)->node;
            if (N(n)->proc == p) {
                f->hdr.type = weak ? BINDER_TYPE_WEAK_BINDER : BINDER_TYPE_BINDER;
                f->binder = N(n)->ptr; f->cookie = N(n)->cookie;
                if (weak) N(n)->weak++; else N(n)->strong++;
                check_node(n);
            } else {
                if (!(r = ref_to(p, n))) goto bad;
                f->binder = 0; f->cookie = 0; f->handle = R(r)->desc;
                ref_change(r, !weak, weak);
            }
            break;
        case BINDER_TYPE_FD:
            if (*fds >= 64) goto bad;
            fd[(*fds)++] = ((struct binder_fd_object *)f)->fd;
            break;
        case BINDER_TYPE_PTR: {
            struct binder_buffer_object *q = (void *)f;
            if (q->length > o->size - extra_at) goto bad;
            memcpy(m + o->off + extra_at, (void *)q->buffer, q->length);
            q->buffer = P(p)->at + o->off + extra_at;
            extra_at += UP(q->length);
            if (q->flags & BINDER_BUFFER_FLAG_HAS_PARENT) {
                struct binder_buffer_object *up = q->parent < i ? (void *)object(m, o, q->parent) : NULL;
                if (!up || up->hdr.type != BINDER_TYPE_PTR || up->length < 8 || q->parent_offset > up->length - 8) goto bad;
                memcpy(m + (up->buffer - P(p)->at) + q->parent_offset, &q->buffer, 8);
            }
            break;
        }
        case BINDER_TYPE_FDA: {
            struct binder_fd_array_object *a = (void *)f;
            u32 *v = a->parent < i ? fd_array(p, m, o, a) : NULL;
            if (!v || *fds + a->num_fds > 64) goto bad;
            for (u32 k = 0; k < a->num_fds; k++) fd[(*fds)++] = v[k];
        }
        }
    }
    (void)d;
    return i;
bad:
    drop_buffer(p, b, i, 0);
    return -1;
}

static const char g_context[] = "u:r:su:s0";

static void transaction(const struct binder_transaction_data *d, u64 extra, int reply) {
    u32 code = BR_FAILED_REPLY, target = 0, n = 0, p, in = 0;
    if (reply) {
        in = T(g_task)->stack;
        if (!in || X(in)->to != g_task) { in = 0; S->faults++; S->fault_line = __LINE__; goto error; }
        T(g_task)->stack = X(in)->to_parent;
        target = X(in)->from;
        if (!target) { free_txn(in); in = 0; code = BR_DEAD_REPLY; goto error; }
        p = T(target)->proc;
    } else {
        if (d->target.handle) { u32 r = ref_of(g_me, d->target.handle); n = r ? R(r)->node : 0; }
        else { n = S->manager[P(g_me)->ctx]; if (!n) { code = BR_DEAD_REPLY; goto error; } }
        if (!n) goto error;
        p = N(n)->proc;
        if (!p) { code = BR_DEAD_REPLY; goto error; }
        if (p == g_me && !d->target.handle) goto error;
        if (!(d->flags & TF_ONE_WAY)) /* somebody there may be waiting for us: then it is their thread's work */
            for (u32 x = T(g_task)->stack; x; x = X(x)->to == g_task ? X(x)->to_parent : X(x)->from_parent)
                if (X(x)->to == g_task && X(x)->from && T(X(x)->from)->proc == p) { target = X(x)->from; break; }
    }
    int context = !reply && (N(n)->flags & FLAT_BINDER_FLAG_TXN_SECURITY_CTX);
    u64 size = UP(d->data_size) + UP(d->offsets_size) + UP(extra) + (context ? 16 : 0);
    if (d->data_size > BUFFER || d->offsets_size > BUFFER || extra > BUFFER || d->offsets_size % 8) goto error;
    u32 b = new_buffer(p, size), x = 0;
    char *m = buffer_of(p);
    if (!b) goto error;
    struct buf *o = B(b);
    o->data = d->data_size; o->offs = d->offsets_size;
    if (!m || !(x = TAKE(K_TXN, txns))) { drop_buffer(p, b, 0, 0); goto error; }
    memcpy(m + o->off, (void *)d->data.ptr.buffer, o->data);
    memcpy(m + o->off + UP(o->data), (void *)d->data.ptr.offsets, o->offs);
    if (context) { o->extra = o->off + size - 16; memcpy(m + o->extra, g_context, sizeof(g_context)); }
    int fd[64], fds = 0;
    u64 id = ++S->id;
    if (translate_objects(p, b, d, UP(o->data) + UP(o->offs), fd, &fds) < 0) { GIVE(K_TXN, txns, x); goto error; }
    if (fds && send_files(p, id, fd, fds)) { drop_buffer(p, b, o->offs / 8, 0); GIVE(K_TXN, txns, x); goto error; }
    int oneway = !reply && (d->flags & TF_ONE_WAY);
    *X(x) = (struct txn){.from = reply || oneway ? 0 : g_task, .from_proc = g_me, .to_proc = p, .code = d->code, .flags = d->flags, .uid = g_id[1],
        .pid = oneway || reply ? 0 : P(g_me)->pid, .buf = b, .node = n, .reply = reply, .fds = fds, .id = id, .live = 1};
    if (!reply) { o->node = n; o->async = oneway; N(n)->strong++; }
    push(&T(g_task)->todo, W_CODE, BR_TRANSACTION_COMPLETE, 0);
    if (reply) {
        T(target)->stack = X(in)->from_parent;
        free_txn(in);
        to_thread(target, W_TXN, x, 0);
        tell_failed();
    } else if (oneway) {
        if (N(n)->async_busy) push(&N(n)->async, W_TXN, x, 0); else { N(n)->async_busy = 1; to_proc(p, W_TXN, x, 0); }
    } else {
        X(x)->from_parent = T(g_task)->stack;
        T(g_task)->stack = x;
        if (target) to_thread(target, W_TXN, x, 0); else to_proc(p, W_TXN, x, 0);
    }
    return;
error:
    if (in) { fail(in, BR_FAILED_REPLY); }
    push(&T(g_task)->todo, W_CODE, code, 0);
    if (reply) tell_failed();
}

static void clear_list(struct list *l) {
    while (l->first) {
        struct work w = pop(l);
        if (w.type == W_TXN) { if (X(w.arg)->from) fail(w.arg, BR_DEAD_REPLY); else free_txn(w.arg); }
        else if (w.type == W_NODE) N(w.arg)->queued = 0;
    }
}
static void end_thread(u32 t) {
    clear_list(&T(t)->todo);
    for (u32 x = T(t)->stack, up; x; x = up) {
        if (X(x)->to == t) { up = X(x)->to_parent; fail(x, BR_DEAD_REPLY); }
        else { up = X(x)->from_parent; X(x)->from = 0; if (X(x)->dead) free_txn(x); }
    }
    UNLINK(P(T(t)->proc)->threads, threads, next, t);
    GIVE(K_THREAD, threads, t);
}
static void end_proc(u32 p) {
    while (P(p)->threads) end_thread(P(p)->threads);
    clear_list(&P(p)->todo);
    while (P(p)->bufs) drop_txn_buffer(p, P(p)->bufs);
    clear_list(&P(p)->todo);
    while (P(p)->refs) { u32 r = P(p)->refs; R(r)->strong += !R(r)->strong && !R(r)->weak; ref_change(r, -(int)R(r)->strong, -(int)R(r)->weak); }
    clear_list(&P(p)->todo);
    for (u32 n = P(p)->nodes, next; n; n = next) {
        next = N(n)->next;
        for (int i = 0; i < 3; i++) if (S->manager[i] == n) S->manager[i] = 0, N(n)->strong--;
        clear_list(&N(n)->async);
        N(n)->proc = N(n)->queued = N(n)->wait_strong = N(n)->wait_weak = 0;
        for (u32 r = 1; r <= S->used[K_REF]; r++) if (R(r)->used && R(r)->node == n && R(r)->death == 1) { R(r)->death = 2; to_proc(R(r)->proc, W_DEAD, r, R(r)->cookie); }
        check_node(n);
    }
    GIVE(K_PROC, procs, p);
}

/* --- the commands of BINDER_WRITE_READ ------------------------------------------------------------------------ */

static int commands(char *c, char *end) {
#define GET(type) ({ type v_; memcpy(&v_, c, sizeof(v_)); c += sizeof(v_); v_; })
    while (end - c >= 4) {
        u32 cmd = GET(u32), r, h;
        switch (cmd) {
        case BC_TRANSACTION: case BC_REPLY: { struct binder_transaction_data d = GET(struct binder_transaction_data); transaction(&d, 0, cmd == BC_REPLY); break; }
        case BC_TRANSACTION_SG: case BC_REPLY_SG: {
            struct binder_transaction_data_sg d = GET(struct binder_transaction_data_sg);
            transaction(&d.transaction_data, d.buffers_size, cmd == BC_REPLY_SG);
            break;
        }
        case BC_FREE_BUFFER: {
            u64 a = GET(u64) - P(g_me)->at;
            for (u32 b = P(g_me)->bufs; b; b = B(b)->next) if (B(b)->off == a) { drop_txn_buffer(g_me, b); break; }
            break;
        }
        case BC_INCREFS: case BC_ACQUIRE: case BC_RELEASE: case BC_DECREFS:
            h = GET(u32);
            r = ref_of(g_me, h);
            if (!r && !h && (cmd == BC_INCREFS || cmd == BC_ACQUIRE) && S->manager[P(g_me)->ctx]) r = ref_to(g_me, S->manager[P(g_me)->ctx]);
            if (!r) break;
            if (cmd == BC_INCREFS) ref_change(r, 0, 1); else if (cmd == BC_ACQUIRE) ref_change(r, 1, 0);
            else if (cmd == BC_RELEASE) { if (R(r)->strong) ref_change(r, -1, 0); } else if (R(r)->weak) ref_change(r, 0, -1);
            break;
        case BC_INCREFS_DONE: case BC_ACQUIRE_DONE: {
            u64 ptr = GET(u64); (void)GET(u64);
            u32 n = node_of(g_me, ptr, 0, 0, 0);
            if (!n) break;
            if (cmd == BC_INCREFS_DONE) N(n)->wait_weak = 0; else N(n)->wait_strong = 0;
            check_node(n);
            break;
        }
        case BC_REGISTER_LOOPER: if (P(g_me)->requested) { P(g_me)->requested--; P(g_me)->started++; } T(g_task)->looper = 1; break;
        case BC_ENTER_LOOPER: T(g_task)->looper = 1; break;
        case BC_EXIT_LOOPER: T(g_task)->looper = 0; break;
        case BC_REQUEST_DEATH_NOTIFICATION: case BC_CLEAR_DEATH_NOTIFICATION: {
            h = GET(u32); u64 cookie = GET(u64);
            if (!(r = ref_of(g_me, h))) break;
            if (cmd == BC_REQUEST_DEATH_NOTIFICATION) {
                if (R(r)->death) break;
                R(r)->death = 1; R(r)->cookie = cookie;
                if (!N(R(r)->node)->proc) { R(r)->death = 2; to_proc(g_me, W_DEAD, r, cookie); }
            } else if (R(r)->death && R(r)->cookie == cookie) {
                if (R(r)->death == 1) to_thread(g_task, W_CLEARED, 0, cookie); else R(r)->death = 3; /* told of it: answer after BC_DEAD_BINDER_DONE */
                if (R(r)->death == 1) R(r)->death = 0;
            }
            break;
        }
        case BC_DEAD_BINDER_DONE: {
            u64 cookie = GET(u64);
            for (r = P(g_me)->refs; r; r = R(r)->next) if (R(r)->death >= 2 && R(r)->cookie == cookie) {
                if (R(r)->death == 3) { R(r)->death = 0; to_thread(g_task, W_CLEARED, 0, cookie); }
                break;
            }
            break;
        }
        default: return -EINVAL;
        }
    }
    return 0;
}

/* Fills the guest's read buffer from what there is to do. Returns the bytes used. */
static size_t answers(char *start, size_t size, int files) {
    char *c = start, *end = start + size;
    /* as the kernel: only a thread that serves, and had nothing of its own to do, gets what is for the whole process */
    int serves = T(g_task)->looper && !T(g_task)->stack && !T(g_task)->todo.first;
#define PUT(v) do { __typeof__(v) v_ = (v); memcpy(c, &v_, sizeof(v_)); c += sizeof(v_); } while (0)
    while (end - c >= 4 + (long)sizeof(struct binder_transaction_data_secctx)) {
        struct thread *t = T(g_task);
        struct list *l = &t->todo;
        if (!l->first) { if (!serves) break; l = &P(g_me)->todo; }
        if (!l->first) break;
        struct work w = pop(l);
        switch (w.type) {
        case W_CODE: PUT(w.arg); if (w.arg != BR_TRANSACTION_COMPLETE) return c - start; break;
        case W_DEAD: PUT((u32)BR_DEAD_BINDER); PUT(w.cookie); return c - start;
        case W_CLEARED: PUT((u32)BR_CLEAR_DEATH_NOTIFICATION_DONE); PUT(w.cookie); break;
        case W_NODE: {
            struct node *n = N(w.arg);
            u64 ptr = n->ptr, cookie = n->cookie;
            n->queued = 0;
            int strong = n->strong || n->wait_strong, weak = strong || n->weak || n->wait_weak;
#define TELL(code) do { PUT((u32)(code)); PUT(ptr); PUT(cookie); } while (0)
            if (weak && !n->told_weak) { n->told_weak = n->wait_weak = 1; TELL(BR_INCREFS); }
            if (strong && !n->told_strong) { n->told_strong = n->wait_strong = 1; TELL(BR_ACQUIRE); }
            if (!strong && n->told_strong) { n->told_strong = 0; TELL(BR_RELEASE); }
            if (!weak && n->told_weak) { n->told_weak = 0; TELL(BR_DECREFS); }
            if (!weak) { UNLINK(P(g_me)->nodes, nodes, next, w.arg); GIVE(K_NODE, nodes, w.arg); }
            break;
        }
        case W_TXN: {
            struct txn *x = X(w.arg);
            struct buf *b = B(x->buf);
            char *m = buffer_of(g_me);
            if (x->fds) {
                int fd[64], k = 0, n = get_files(files, x->id, fd);
                for (u32 i = 0; i < b->offs / 8 && k < n; i++) {
                    struct binder_object_header *h = object(m, b, i);
                    if (h->type == BINDER_TYPE_FD) { struct binder_fd_object *f = (void *)h; f->pad_binder = 0; f->fd = fd[k++]; }
                    else if (h->type == BINDER_TYPE_FDA) {
                        struct binder_fd_array_object *a = (void *)h;
                        u32 *v = fd_array(g_me, m, b, a);
                        for (u32 j = 0; v && j < a->num_fds && k < n; j++) v[j] = fd[k++];
                    }
                }
            }
            struct binder_transaction_data_secctx d = {.transaction_data = {.code = x->code, .flags = x->flags, .sender_pid = x->pid, .sender_euid = x->uid,
                .data_size = b->data, .offsets_size = b->offs, .data.ptr = {P(g_me)->at + b->off, P(g_me)->at + b->off + UP(b->data)}}};
            if (!x->reply) { d.transaction_data.target.ptr = N(x->node)->ptr; d.transaction_data.cookie = N(x->node)->cookie; }
            if (b->extra) { d.secctx = P(g_me)->at + b->extra; PUT((u32)BR_TRANSACTION_SEC_CTX); PUT(d); }
            else { PUT((u32)(x->reply ? BR_REPLY : BR_TRANSACTION)); PUT(d.transaction_data); }
            if (!x->reply && !(x->flags & TF_ONE_WAY)) { x->to = g_task; x->to_parent = t->stack; t->stack = w.arg; } else free_txn(w.arg);
            return c - start;
        }
        }
    }
    return c - start;
}

static long write_read(struct binder_write_read *w, int fd, int files, u32 me, u32 task) {
    if (w->write_size > w->write_consumed) {
        int bad = commands((char *)w->write_buffer + w->write_consumed, (char *)w->write_buffer + w->write_size);
        w->write_consumed = w->write_size;
        if (bad) return bad;
    }
    if (!w->read_size) return 0;
    char *out = (char *)w->read_buffer + w->read_consumed;
    size_t size = w->read_size - w->read_consumed, used = 0;
    if (size < 128) return -EINVAL;
    int blocking = -1;
    for (;;) {
        g_me = me; g_task = task; /* others had the lock meanwhile */
        struct thread *t = T(task);
        t->waiting = 0;
        used = answers(out + 4, size - 4, files);
        if (P(me)->signaled && !P(me)->todo.first) { char c; while (CALL(recvfrom, fd, &c, 1, MSG_DONTWAIT, 0, 0) > 0) {} P(me)->signaled = 0; }
        if (used) break;
        if (blocking < 0) blocking = !(CALL(fcntl, fd, F_GETFL) & O_NONBLOCK);
        if (!blocking) return -EAGAIN;
        t->waiting = !t->stack && t->looper ? 2 : 1;
        u32 seq = t->seq;
        unlock();
        long r = CALL(futex, &t->seq, FUTEX_WAIT, seq, 0);
        lock();
        if (r == -EINTR && t->seq == seq) { t->waiting = 0; return -EINTR; }
    }
    u32 first = BR_NOOP;
    struct proc *p = P(me);
    if (T(task)->looper && !p->requested && p->started < p->max_threads) {
        u32 t = p->threads;
        while (t && T(t)->waiting != 2) t = T(t)->next;
        if (!t) { p->requested = 1; first = BR_SPAWN_LOOPER; }
    }
    memcpy(out, &first, 4);
    w->read_consumed += 4 + used;
    return 0;
}

/* --- the device ---------------------------------------------------------------------------------------------- */

static int binder_context(const char *guest) {
    static const char *const names[] = {"binder", "hwbinder", "vndbinder"};
    if (!starts(guest, "/dev/")) return -1;
    guest += 5;
    if (starts(guest, "binderfs/")) guest += 9;
    for (int i = 0; i < 3; i++) if (same(guest, names[i])) return i;
    return -1;
}

static long map_state(void) {
    if (S) return 0;
    char path[320];
    buffer_path(path, 0);
    int fd = CALL(openat, AT_FDCWD, path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return fd;
    long m = CALL(mmap, 0, sizeof(struct state), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CALL(close, fd);
    if (FAILED(m)) return m;
    S = (void *)m;
    return 0;
}

static long binder_open(int ctx, long flags) {
    struct sockaddr_un a;
    char path[320];
    long bad = map_state();
    if (bad) return bad;
    u32 pid = CALL(getpid);
    size_t slot = 0;
    while (slot < NELEM(g_open) && g_open[slot].pid == pid) slot++;
    if (slot == NELEM(g_open)) return -EMFILE;
    lock();
    u32 p = TAKE(K_PROC, procs);
    if (!p) { unlock(); return -ENOMEM; }
    u32 serial = ++S->serial;
    *P(p) = (struct proc){.used = 1, .pid = pid, .uid = g_id[1], .ctx = ctx, .serial = serial};
    unlock();
    buffer_path(path, p);
    int fd = CALL(openat, AT_FDCWD, path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    CALL(ftruncate, fd, BUFFER);
    CALL(close, fd);
    fd = CALL(socket, AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | (flags & O_NONBLOCK), 0);
    socklen_t n = socket_name(&a, "p", serial);
    bad = CALL(bind, fd, &a, n);
    int files = CALL(socket, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    n = socket_name(&a, "f", serial);
    if (!bad) bad = CALL(bind, files, &a, n);
    if (!bad) bad = CALL(listen, files, 4096);
    int watch = CALL(socket, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    n = socket_name(&a, "w", 0);
    if (!bad) bad = CALL(connect, watch, &a, n);
    u32 hello[2] = {p, serial};
    if (!bad && CALL(sendto, watch, hello, 8, MSG_NOSIGNAL, 0, 0) != 8) bad = -EPIPE;
    if (bad) { CALL(close, fd); CALL(close, files); CALL(close, watch); lock(); GIVE(K_PROC, procs, p); unlock(); return bad; }
    g_open[slot].proc = p; g_open[slot].fd = fd; g_open[slot].files = files; g_open[slot].watch = watch;
    g_open[slot].pid = pid;
    return fd;
}

static int binder_slot(int fd) {
    u32 pid = 0;
    for (size_t i = 0; i < NELEM(g_open); i++) if (g_open[i].pid && g_open[i].fd == fd && g_open[i].pid == (pid ? pid : (pid = CALL(getpid)))) return i;
    return -1;
}

static long binder_mmap(long *a) {
    int s = binder_slot(a[4]);
    if (s < 0) return CALL(mmap, a[0], a[1], a[2], a[3], a[4], a[5]);
    char path[320];
    u32 p = g_open[s].proc;
    unsigned long size = a[1] < BUFFER ? a[1] : BUFFER;
    buffer_path(path, p);
    int fd = CALL(openat, AT_FDCWD, path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return fd;
    long m = CALL(mmap, a[0], size, PROT_READ, MAP_SHARED, fd, 0);
    CALL(close, fd);
    if (!FAILED(m)) { lock(); P(p)->at = m; P(p)->size = size; unlock(); }
    return m;
}

static long binder_ioctl(long *a) {
    int s = binder_slot(a[0]);
    if (s < 0) {
        long r = CALL(ioctl, a[0], a[1], a[2]);
        return r == -ENOTTY && (u32)a[1] == _IOW('b', 0, u64) ? 0 : r; /* the caches of an ion buffer: ordinary memory needs nothing */
    }
    u32 me = g_open[s].proc, tid = CALL(gettid), t;
    void *arg = (void *)a[2];
    long r = 0;
    lock();
    for (t = P(me)->threads; t && T(t)->tid != tid; t = T(t)->next) {}
    if (!t) {
        if (!(t = TAKE(K_THREAD, threads))) { unlock(); return -ENOMEM; }
        T(t)->tid = tid; T(t)->proc = me; T(t)->next = P(me)->threads; P(me)->threads = t;
    }
    g_me = me; g_task = t;
    switch ((u32)a[1]) {
    case (u32)BINDER_WRITE_READ: r = write_read(arg, g_open[s].fd, g_open[s].files, me, t); break;
    case (u32)BINDER_VERSION: *(int *)arg = BINDER_CURRENT_PROTOCOL_VERSION; break;
    case (u32)BINDER_SET_MAX_THREADS: P(me)->max_threads = *(u32 *)arg; break;
    case (u32)BINDER_THREAD_EXIT: end_thread(t); break;
    case (u32)BINDER_SET_CONTEXT_MGR: case (u32)BINDER_SET_CONTEXT_MGR_EXT: {
        struct flat_binder_object none = {0}, *o = (u32)a[1] == (u32)BINDER_SET_CONTEXT_MGR_EXT ? arg : &none;
        u32 n = S->manager[P(me)->ctx] ? 0 : node_of(me, o->binder, o->cookie, o->flags, 1);
        if (!n) { r = -EBUSY; break; }
        S->manager[P(me)->ctx] = n;
        N(n)->strong++; N(n)->told_strong = N(n)->told_weak = 1;
        break;
    }
    default: r = -EINVAL;
    }
    g_me = g_task = 0;
    unlock();
    return r;
}

/* Started once per guest, before it: makes the state, then waits for processes to end. Ends with the guest. */
static _Noreturn void watch_loop(int listener) {
    static struct pollfd f[PROCS + 1]; static u32 who[PROCS + 1][2];
    int n = 1;
    f[0] = (struct pollfd){.fd = listener, .events = POLLIN};
    for (;;) {
        CALL(ppoll, f, n, 0, 0, 8);
        for (int i = n - 1; i >= 1; i--) if (f[i].revents) {
            if (!who[i][0] && CALL(recvfrom, f[i].fd, who[i], 8, MSG_DONTWAIT, 0, 0) == 8) { f[i].events = POLLRDHUP; continue; }
            lock();
            g_me = g_task = 0;
            if (who[i][0] && P(who[i][0])->serial == who[i][1]) end_proc(who[i][0]);
            unlock();
            CALL(close, f[i].fd);
            f[i] = f[--n]; who[i][0] = who[n][0]; who[i][1] = who[n][1];
        }
        if (f[0].revents && n < PROCS + 1) {
            int c = CALL(accept4, listener, 0, 0, SOCK_CLOEXEC);
            if (c >= 0) { f[n] = (struct pollfd){.fd = c, .events = POLLIN}; who[n][0] = 0; n++; }
        }
    }
}
static void binder_start(void) {
    char path[320];
    struct sockaddr_un a;
    buffer_path(path, 0);
    path[len(path) - 2] = 0;
    CALL(mkdirat, AT_FDCWD, path, 0700);
    int listener = CALL(socket, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    socklen_t n = socket_name(&a, "w", 0);
    if (CALL(bind, listener, &a, n)) { CALL(close, listener); return; } /* this guest already has one */
    CALL(listen, listener, 256);
    buffer_path(path, 0);
    CALL(unlinkat, AT_FDCWD, path, 0);
    int fd = CALL(openat, AT_FDCWD, path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0 || CALL(ftruncate, fd, sizeof(struct state))) die("cannot make", path);
    CALL(close, fd);
    u32 guest = CALL(getpid);
    long pid = CALL(clone, SIGCHLD, 0, 0, 0, 0);
    if (!pid) {
        CALL(prctl, PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0); /* ends with the guest's first process */
        if (CALL(getppid) != guest) CALL(exit_group, 0);
        CALL(setsid);
        if (map_state()) die("cannot map", path);
        watch_loop(listener);
    }
    CALL(close, listener);
}
