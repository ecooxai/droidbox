#define _GNU_SOURCE
/* droidbox's engine for phones without root.
 *
 * Runs a guest program inside an ordinary app. The guest's file system is a folder of the app. A seccomp filter turns
 * the few system calls that matter (paths, identities, signals, exec) into SIGSYS in the calling thread; the handler
 * here, in the same process, carries them out with changed arguments. All others go straight to the kernel, so there
 * is no tracer and no switch to another process.
 *
 * The kernel starts this program in place of each guest program; it loads that one and its linker the way the kernel
 * would, and jumps there. It shares the process with the guest's libc, so it uses no libc and no thread storage.
 *
 * usage: engine 0 ROOT PROGRAM(in the guest) ARGV0 [ARGS...]      later starts, by the guest's execve:
 *        engine 1 ROOT IDS PROGRAM ARGV0 [ARGS...]
 *
 * This is a compatibility layer, not a wall: a guest program that wants out can get out, as far as the app itself may. */
#include <asm/sigcontext.h>
#include <asm/unistd.h>
#include <elf.h>
#include <linux/audit.h>
#include <linux/errno.h>
#include <linux/fcntl.h>
#include <linux/filter.h>
#include <linux/netlink.h>
#include <linux/prctl.h>
#include <linux/seccomp.h>
#include <linux/un.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/ucontext.h>

#define PATH 4096
#define NELEM(a) (sizeof(a) / sizeof(*(a)))
#define FAILED(r) ((unsigned long)(r) > -4096ul)

/* --- system calls of our own: all from one place, which the filter lets through ------------------------------ */

long dbx_call(long nr, long a, long b, long c, long d, long e, long f);
extern char dbx_after_call[], dbx_restorer[];
#if defined(__x86_64__)
#define AUDIT AUDIT_ARCH_X86_64
#define MACHINE EM_X86_64
__asm__(".text\n.globl dbx_call\ndbx_call:\n mov %rdi,%rax\n mov %rsi,%rdi\n mov %rdx,%rsi\n mov %rcx,%rdx\n mov %r8,%r10\n"
        " mov %r9,%r8\n mov 8(%rsp),%r9\n syscall\n.globl dbx_after_call\ndbx_after_call:\n ret\n"
        ".globl dbx_restorer\ndbx_restorer:\n mov $15,%eax\n syscall\n"
        ".globl _start\n_start:\n mov %rsp,%rdi\n and $-16,%rsp\n call begin\n hlt\n");
static _Noreturn void jump(unsigned long pc, unsigned long *sp) {
    __asm__ volatile("mov %0,%%rsp\n xor %%edx,%%edx\n xor %%ebp,%%ebp\n jmp *%1" ::"r"(sp), "r"(pc) : "rdx");
    __builtin_unreachable();
}
#define G(uc, r) ((uc)->uc_mcontext.gregs[r])
#define ARGS(uc) {G(uc, REG_RDI), G(uc, REG_RSI), G(uc, REG_RDX), G(uc, REG_R10), G(uc, REG_R8), G(uc, REG_R9)}
#define RESULT(uc) G(uc, REG_RAX)
#elif defined(__aarch64__)
#define AUDIT AUDIT_ARCH_AARCH64
#define MACHINE EM_AARCH64
__asm__(".text\n.globl dbx_call\ndbx_call:\n mov x8,x0\n mov x0,x1\n mov x1,x2\n mov x2,x3\n mov x3,x4\n mov x4,x5\n mov x5,x6\n"
        " svc #0\n.globl dbx_after_call\ndbx_after_call:\n ret\n.globl dbx_restorer\ndbx_restorer:\n mov x8,#139\n svc #0\n"
        ".globl _start\n_start:\n mov x0,sp\n bl begin\n brk #0\n");
static _Noreturn void jump(unsigned long pc, unsigned long *sp) {
    __asm__ volatile("mov sp,%0\n mov x0,#0\n mov x29,#0\n mov x30,#0\n br %1" ::"r"(sp), "r"(pc) : "x0", "x30");
    __builtin_unreachable();
}
#define ARGS(uc) {(uc)->uc_mcontext.regs[0], (uc)->uc_mcontext.regs[1], (uc)->uc_mcontext.regs[2], \
                  (uc)->uc_mcontext.regs[3], (uc)->uc_mcontext.regs[4], (uc)->uc_mcontext.regs[5]}
#define RESULT(uc) (uc)->uc_mcontext.regs[0]
#endif
#define C6(n, a, b, c, d, e, f, ...) dbx_call(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))
#define CALL(n, ...) C6(__NR_##n, ##__VA_ARGS__, 0, 0, 0, 0, 0, 0)

/* --- what a libc would have ---------------------------------------------------------------------------------- */

void *memcpy(void *d, const void *s, size_t n) {
    char *a = d; const char *b = s;
#if defined(__x86_64__)
    __asm__ volatile("rep movsb" : "+D"(a), "+S"(b), "+c"(n) :: "memory");
#else
    typedef uint64_t __attribute__((aligned(1), may_alias)) word;
    for (; n >= 8; n -= 8, a += 8, b += 8) *(word *)a = *(const word *)b;
    while (n--) *a++ = *b++;
#endif
    return d;
}
void *memset(void *d, int v, size_t n) { volatile char *a = d; while (n--) *a++ = v; return d; }
static size_t len(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static int starts(const char *s, const char *with) { while (*with) if (*s++ != *with++) return 0; return 1; }
static int same(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static int ends(const char *s, const char *with) { size_t n = len(s), m = len(with); return n >= m && same(s + n - m, with); }
/* PATH is under, or is, DIR. */
static int in(const char *path, const char *dir) { size_t n = len(dir); return starts(path, dir) && (!path[n] || path[n] == '/'); }
static void say(const char *s) { CALL(write, 2, s, len(s)); }
static _Noreturn void die(const char *what, const char *more) {
    say("droidbox: "); say(what); say(" "); say(more); say("\n");
    CALL(exit_group, 127);
    __builtin_unreachable();
}
static char *number(char *p, unsigned v) {
    char t[12]; int n = 0;
    do t[n++] = '0' + v % 10; while (v /= 10);
    while (n) *p++ = t[--n];
    *p = 0;
    return p;
}

/* --- state, the same in every guest process ------------------------------------------------------------------- */

static char g_engine[512], g_root[256], g_exe[PATH];
static size_t g_root_len;
static char g_downloads[256]; /* the phone's folder of that name, or empty */
static size_t g_downloads_len;
static unsigned g_host_uid;
static unsigned g_id[6]; /* real, effective, saved user; the same for the group */

/* --- paths ---------------------------------------------------------------------------------------------------- */

static const char *const g_host_dirs[] = {"/proc", "/sys"};
static const char *const g_host_devices[] = {"/dev/null", "/dev/zero", "/dev/full", "/dev/random", "/dev/urandom", "/dev/tty",
    "/dev/ptmx", "/dev/pts", "/dev/fd", "/dev/ashmem"};

/* The guest gets files of its own for: kernel settings that its init insists on, and USB, which
   init would look for each time it does anything, while apps may not */
static const char *const g_own_settings[] = {"/proc/sys/kernel/kptr_restrict", "/proc/sys/vm/mmap_rnd_bits",
    "/proc/sys/vm/mmap_rnd_compat_bits", "/sys/class/udc"};

static int of_host(const char *g) {
    if (starts(g, "/proc/") || starts(g, "/sys/")) for (size_t i = 0; i < NELEM(g_own_settings); i++) if (same(g, g_own_settings[i])) return 0;
    for (size_t i = 0; i < NELEM(g_host_dirs); i++) if (in(g, g_host_dirs[i])) return 1;
    if (starts(g, "/dev/")) for (size_t i = 0; i < NELEM(g_host_devices); i++) if (in(g, g_host_devices[i])) return 1;
    return 0;
}
/* The storage that apps share needs FUSE elsewhere. Here it is the folder behind it, and Download in it the phone's own */
#define SHARED "/storage/emulated"
#define DOWNLOADS SHARED "/0/Download"
#define MEDIA "/data/media"
static const char *in_downloads(const char *g) {
    if (!g_downloads_len) return NULL;
    if (in(g, DOWNLOADS)) return g + sizeof(DOWNLOADS) - 1;
    return in(g, MEDIA "/0/Download") ? g + sizeof(MEDIA "/0/Download") - 1 : NULL;
}
/* Where a guest path without links is on the phone */
static int host_path(const char *g, char *out) {
    size_t n = 0;
    const char *own = in_downloads(g);
    if (own) {
        memcpy(out, g_downloads, n = g_downloads_len);
        g = own;
    } else if (!of_host(g)) {
        memcpy(out, g_root, n = g_root_len);
        if (in(g, SHARED)) { memcpy(out + n, MEDIA, sizeof(MEDIA) - 1); n += sizeof(MEDIA) - 1; g += sizeof(SHARED) - 1; }
        if (in(g, "/apex")) { memcpy(out + n, "/system", 7); n += 7; }
    }
    size_t l = len(g);
    if (n + l >= PATH) return -ENAMETOOLONG;
    memcpy(out + n, g, l + 1);
    if (!out[0]) out[0] = '/', out[1] = 0;
    return 0;
}
/* The other way round, in place. Returns the new length. */
static size_t shown_as(char *h, size_t n, size_t cut, const char *as) { /* the first CUT letters of H become AS */
    size_t l = len(as);
    if (n - cut + l >= PATH) return n;
    if (l > cut) for (size_t i = n; i-- > cut;) h[i - cut + l] = h[i];
    else for (size_t i = cut; i < n; i++) h[i - cut + l] = h[i];
    memcpy(h, as, l);
    return n - cut + l;
}
static size_t guest_path(char *h, size_t n) {
    if (g_downloads_len && n >= g_downloads_len && starts(h, g_downloads) && (n == g_downloads_len || h[g_downloads_len] == '/'))
        return shown_as(h, n, g_downloads_len, DOWNLOADS);
    if (n < g_root_len || !starts(h, g_root) || (n > g_root_len && h[g_root_len] != '/')) return n;
    size_t cut = g_root_len;
    size_t media = cut + sizeof(MEDIA) - 1;
    if (n >= media && starts(h + cut, MEDIA) && (n == media || h[media] == '/')) return shown_as(h, n, media, SHARED);
    if (n >= cut + 12 && starts(h + cut, "/system/apex")) cut += 7;
    memcpy(h, h + cut, n -= cut);
    if (!n) h[n++] = '/';
    return n;
}

/* Whether G and the REST of the path after it are one of the guest's own settings */
static int settings_ahead(const char *g, const char *rest) {
    size_t n = len(g);
    for (size_t i = 0; i < NELEM(g_own_settings); i++)
        if (starts(g_own_settings[i], g) && same(g_own_settings[i] + n, rest)) return 1;
    return 0;
}

#define NOFOLLOW 1
/* Finds what the guest means by PATH, following links as they are for the guest. Results: the path for the kernel,
 * and in g (may be NULL) the guest's own full path. */
static __attribute__((noinline)) int translate(int dir, const char *path, int how, char *out, char *g_out) {
    char g[PATH], rest[PATH], link[PATH];
    size_t n = 0, r = len(path);
    if (!r) return -ENOENT;
    if (r >= PATH) return -ENAMETOOLONG;
    if (path[0] != '/') {
        char p[40] = "/proc/self/cwd";
        if (dir != AT_FDCWD) { memcpy(p, "/proc/self/fd/", 14); number(p + 14, (unsigned)dir); }
        long k = CALL(readlinkat, AT_FDCWD, p, g, PATH - 1);
        if (k < 0) return dir == AT_FDCWD ? (int)k : -EBADF;
        n = guest_path(g, k);
        if (n == 1) n = 0;
    }
    memcpy(rest, path, r + 1);
    char *p = rest;
    int links = 0;
    for (;;) {
        while (*p == '/') p++;
        if (!*p) break;
        char *e = p;
        while (*e && *e != '/') e++;
        size_t l = e - p;
        if (l == 1 && p[0] == '.') { p = e; continue; }
        if (l == 2 && p[0] == '.' && p[1] == '.') { while (n && g[--n] != '/') {} p = e; continue; }
        if (n + l + 2 >= PATH) return -ENAMETOOLONG;
        size_t before = n;
        g[n++] = '/';
        memcpy(g + n, p, l);
        g[n += l] = 0;
        p = e;
        char *q = p;
        while (*q == '/') q++;
        if (!*q && (how & NOFOLLOW) && !*p) break;
        if (of_host(g) && !(starts(p, "/") && settings_ahead(g, p))) { /* the kernel can follow these itself */
            if (*p) { size_t m = len(p); if (n + m >= PATH) return -ENAMETOOLONG; memcpy(g + n, p, m + 1); n += m; }
            break;
        }
        int bad = host_path(g, out);
        if (bad) return bad;
        long k = CALL(readlinkat, AT_FDCWD, out, link, PATH - 1);
        if (k < 0) continue;
        if (++links > 40) return -ELOOP;
        size_t m = len(p);
        if (k + m >= PATH) return -ENAMETOOLONG;
        char t[256]; /* the rest is moved behind the link's text; both are in the same place */
        if (m >= sizeof(t)) return -ENAMETOOLONG;
        memcpy(t, p, m + 1);
        memcpy(rest, link, k);
        memcpy(rest + k, t, m + 1);
        p = rest;
        n = link[0] == '/' ? 0 : before;
    }
    if (!n) g[n++] = '/';
    g[n] = 0;
    if (g_out) memcpy(g_out, g, n + 1);
    return host_path(n == 1 ? "" : g, out);
}

/* --- loading a program ---------------------------------------------------------------------------------------- */

struct loaded { unsigned long base, entry, phdr, phnum; char interp[256]; };
static int prot(int f) { return (f & PF_R ? PROT_READ : 0) | (f & PF_W ? PROT_WRITE : 0) | (f & PF_X ? PROT_EXEC : 0); }

static int load(const char *host, struct loaded *o) {
    Elf64_Ehdr h;
    Elf64_Phdr ph[24];
    long fd = CALL(openat, AT_FDCWD, host, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fd;
    int bad = -ENOEXEC;
    if (CALL(pread64, fd, &h, sizeof(h), 0) != sizeof(h) || *(unsigned *)h.e_ident != 0x464c457f || h.e_machine != MACHINE ||
        h.e_phnum > NELEM(ph) || CALL(pread64, fd, ph, h.e_phnum * sizeof(*ph), h.e_phoff) < 0) goto out;
    unsigned long lo = -1ul, hi = 0, pg = 4095;
    o->interp[0] = 0;
    for (int i = 0; i < h.e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD) {
            if (ph[i].p_vaddr < lo) lo = ph[i].p_vaddr & ~pg;
            if (ph[i].p_vaddr + ph[i].p_memsz > hi) hi = ph[i].p_vaddr + ph[i].p_memsz;
        } else if (ph[i].p_type == PT_INTERP && ph[i].p_filesz <= sizeof(o->interp))
            CALL(pread64, fd, o->interp, ph[i].p_filesz, ph[i].p_offset);
    }
    hi = (hi + pg) & ~pg;
    long at = CALL(mmap, h.e_type == ET_EXEC ? lo : 0, hi - lo, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | (h.e_type == ET_EXEC ? MAP_FIXED : 0), -1, 0);
    if (FAILED(at)) { bad = at; goto out; }
    unsigned long bias = at - lo;
    o->phdr = 0;
    for (int i = 0; i < h.e_phnum; i++) {
        Elf64_Phdr *p = &ph[i];
        if (p->p_type != PT_LOAD) continue;
        unsigned long s = (bias + p->p_vaddr) & ~pg, fe = bias + p->p_vaddr + p->p_filesz, e = (bias + p->p_vaddr + p->p_memsz + pg) & ~pg;
        unsigned long fp = (fe + pg) & ~pg;
        if (p->p_filesz) {
            long m = CALL(mmap, s, fe - s, prot(p->p_flags), MAP_PRIVATE | MAP_FIXED, fd, p->p_offset & ~pg);
            if (FAILED(m)) { bad = m; goto out; }
        } else fp = s;
        if (e > fp) {
            long m = CALL(mmap, fp, e - fp, prot(p->p_flags), MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0);
            if (FAILED(m)) { bad = m; goto out; }
        }
        if (p->p_memsz > p->p_filesz && (p->p_flags & PF_W) && fp > fe) memset((void *)fe, 0, fp - fe);
        if (h.e_phoff >= p->p_offset && h.e_phoff < p->p_offset + p->p_filesz) o->phdr = bias + p->p_vaddr + h.e_phoff - p->p_offset;
    }
    o->base = bias;
    o->entry = bias + h.e_entry;
    o->phnum = h.e_phnum;
    bad = 0;
out:
    CALL(close, fd);
    return bad;
}

/* The guest's execve: the kernel starts this engine again, which then loads the program. */
static __attribute__((noinline)) long guest_exec(int dir, const char *path, char *const *argv, char *const *envp) {
    char host[PATH], g[PATH], head[256], ids[80], *q = ids;
    int bad = translate(dir, path, 0, host, g);
    if (bad) return bad;
    if ((bad = CALL(faccessat, AT_FDCWD, host, 1))) return bad;
    long fd = CALL(openat, AT_FDCWD, host, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fd;
    memset(head, 0, sizeof(head));
    long got = CALL(pread64, fd, head, sizeof(head) - 1, 0);
    CALL(close, fd);
    if (got < 4) return -ENOEXEC;
    size_t n = 0;
    while (argv && argv[n]) n++;
    const char *more[3];
    size_t extra = 0;
    const char *program = g;
    if (head[0] == '#' && head[1] == '!') {
        char *p = head + 2, *e;
        while (*p == ' ') p++;
        for (e = p; *e && *e != '\n' && *e != ' '; e++) {}
        char *option = NULL;
        if (*e == ' ') { *e++ = 0; while (*e == ' ') e++; if (*e && *e != '\n') option = e; while (*e && *e != '\n') e++; }
        *e = 0;
        program = p;
        more[extra++] = p;
        if (option) more[extra++] = option;
        more[extra++] = path;
    } else if (head[0] != 0x7f) return -ENOEXEC;
    for (int i = 0; i < 6; i++) { q = number(q, g_id[i]); *q++ = ','; }
    *q = 0;
    size_t size = (n + 12) * sizeof(char *);
    const char **v = (void *)CALL(mmap, 0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (FAILED(v)) return -ENOMEM;
    size_t k = 0;
    v[k++] = g_engine; v[k++] = "1"; v[k++] = g_root; v[k++] = ids; v[k++] = program;
    for (size_t i = 0; i < extra; i++) v[k++] = more[i];
    for (size_t i = extra ? 1 : 0; i < n; i++) v[k++] = argv[i];
    if (!n && !extra) v[k++] = program;
    v[k] = NULL;
    long r = CALL(execve, g_engine, v, envp);
    CALL(munmap, v, size);
    return r;
}

#define SYSBIT (1ul << (SIGSYS - 1))
#include "binder.c"

/* --- the calls that are changed ------------------------------------------------------------------------------- */

/* Which arguments are a folder and a path, and which holds flags where 0x100 is AT_SYMLINK_NOFOLLOW */
enum { FOLLOW = 0, FLAGS = 1, STAY = 2 };
struct path_call { short nr; signed char dir, path, follow, flags; };
static const struct path_call g_path_calls[] = {
    {__NR_openat, 0, 1, FLAGS, 2}, {__NR_newfstatat, 0, 1, FLAGS, 3}, {__NR_faccessat, 0, 1, FOLLOW, 0},
    {__NR_mkdirat, 0, 1, STAY, 0}, {__NR_mknodat, 0, 1, STAY, 0}, {__NR_unlinkat, 0, 1, STAY, 0},
    {__NR_fchmodat, 0, 1, FOLLOW, 0}, {__NR_utimensat, 0, 1, FLAGS, 3}, {__NR_statx, 0, 1, FLAGS, 2},
    {__NR_statfs, -1, 0, FOLLOW, 0}, {__NR_truncate, -1, 0, FOLLOW, 0}, {__NR_chdir, -1, 0, FOLLOW, 0},
    {__NR_inotify_add_watch, -1, 1, FOLLOW, 0}, {__NR_symlinkat, 1, 2, STAY, 0},
    {__NR_listxattr, -1, 0, FOLLOW, 0}, {__NR_llistxattr, -1, 0, STAY, 0},
};
/* Calls that need a privilege, for things which here simply are as they are */
static const short g_ignored[] = {__NR_umount2, __NR_setgroups, __NR_capset, __NR_chroot, __NR_unshare, __NR_setns, __NR_sethostname, __NR_setdomainname, __NR_swapon,
    __NR_init_module, __NR_finit_module, __NR_delete_module, __NR_syslog, __NR_settimeofday, __NR_clock_settime, __NR_seccomp};
/* Tried, and fine if not permitted: priorities and limits */
static const short g_tried[] = {__NR_setpriority, __NR_prlimit64, __NR_sched_setscheduler, __NR_sched_setparam, __NR_sched_setattr, __NR_ioprio_set,
    __NR_mlockall};
/* prctl's options that need a privilege; and seccomp, as filters of the guest would not know the engine */
static const short g_prctl[] = {PR_CAPBSET_DROP, PR_SET_SECUREBITS, PR_CAP_AMBIENT, PR_SET_SECCOMP,
    PR_SET_DUMPABLE /* the app could not see that such a process is the guest's, and end it */};
static const short g_other[] = {__NR_mount, __NR_fchownat, __NR_readlinkat, __NR_getcwd, __NR_execve, __NR_execveat, __NR_renameat, __NR_renameat2,
    __NR_linkat, __NR_fstat, __NR_getuid, __NR_geteuid, __NR_getgid, __NR_getegid, __NR_getresuid, __NR_getresgid, __NR_setuid,
    __NR_setgid, __NR_setreuid, __NR_setregid, __NR_setresuid, __NR_setresgid, __NR_setfsuid, __NR_setfsgid, __NR_capget, __NR_bind,
    __NR_connect, __NR_getxattr, __NR_lgetxattr, __NR_fgetxattr, __NR_rt_sigaction, __NR_rt_sigprocmask, __NR_reboot, __NR_getsockname, __NR_getpeername,
    __NR_timerfd_create, __NR_sigaltstack, __NR_fchown, __NR_setxattr, __NR_lsetxattr, __NR_fsetxattr, __NR_socket};

struct k_sigaction { void *handler; unsigned long flags; void *restorer; unsigned long mask; };

/* Who each guest process says it is, by its number, for those that ask about the other end of a socket. An entry counts
   only for the process that began at that time; one that was forked and changed nothing is what its parent is. */
struct who { u32 uid, gid; u64 since; };
#define PIDS (1 << 22)
static struct who *g_who; /* [0].uid is the process number of the guest's init */
static int g_init;

static u64 process_stat(u32 pid, u32 *parent) {
    char p[40] = "/proc/", b[512], *q = b;
    char *e = number(p + 6, pid);
    memcpy(e, "/stat", 6);
    long fd = CALL(openat, AT_FDCWD, p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    long n = CALL(read, fd, b, sizeof(b) - 1);
    CALL(close, fd);
    if (n <= 0) return 0;
    b[n] = 0;
    for (long i = 0; i < n; i++) if (b[i] == ')') q = b + i; /* the name may hold spaces */
    u64 v = 0;
    for (int field = 2; *q && field < 22; field++) {
        while (*q && *q != ' ') q++;
        while (*q == ' ') q++;
        if (field == 3 || field == 21) for (v = 0; *q >= '0' && *q <= '9'; q++) v = v * 10 + *q - '0';
        if (field == 3) *parent = v;
    }
    return v;
}
static void tell_ids(void) {
    u32 pid = CALL(getpid), parent;
    if (g_who && pid < PIDS) g_who[pid] = (struct who){g_id[1], g_id[4], process_stat(pid, &parent)};
}
static void open_ids(void) {
    char p[sizeof(g_root) + 16];
    memcpy(p, g_root, g_root_len);
    memcpy(p + g_root_len, "/dev/.who", 10);
    long fd = CALL(openat, AT_FDCWD, p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return;
    CALL(ftruncate, fd, PIDS * sizeof(struct who)); /* takes only the space of what is written */
    long m = CALL(mmap, 0, PIDS * sizeof(struct who), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CALL(close, fd);
    if (!FAILED(m)) g_who = (void *)m;
    tell_ids();
    if (g_init) g_who[0].uid = CALL(getpid);
}
/* Who a process of the guest is */
static void find_ids(u32 pid, u32 *uid, u32 *gid) {
    u32 parent = 0;
    if (g_who) for (int up = 0; up < 8 && pid > 0 && pid < PIDS; up++, pid = parent) {
        struct who w = g_who[pid];
        u64 since = process_stat(pid, &parent);
        if (w.since && (w.since == since || !since)) { *uid = w.uid; *gid = w.gid; return; }
        if (!since) return;
    }
}
static u32 process_of(const char *g, const char **rest) { /* /proc/PID... */
    u32 pid = 0;
    if (!starts(g, "/proc/")) return 0;
    for (g += 6; *g >= '0' && *g <= '9'; g++) pid = pid * 10 + *g - '0';
    *rest = g;
    return pid;
}
/* The owners that the kernel writes into /proc/PID/status are all the app: a copy with those of the guest */
static __attribute__((noinline)) long guest_status(u32 pid, long fd, int flags) {
    char b[4096], o[4096 + 128];
    long n = CALL(read, fd, b, sizeof(b)), m = 0;
    u32 id[2] = {g_host_uid, g_host_uid};
    find_ids(pid, id, id + 1);
    long copy = n > 0 && id[0] != g_host_uid ? CALL(memfd_create, "status", flags & O_CLOEXEC ? 1 : 0) : -1;
    if (copy < 0) { CALL(lseek, fd, 0, 0); return fd; }
    for (long i = 0; i < n;) {
        int which = b[i] == 'U' && n - i > 4 && b[i + 1] == 'i' && b[i + 2] == 'd' ? 0 : b[i] == 'G' && n - i > 4 && b[i + 1] == 'i' && b[i + 2] == 'd' ? 1 : -1;
        if (which >= 0) {
            memcpy(o + m, b + i, 4); m += 4;
            for (int k = 0; k < 4; k++) { o[m++] = '\t'; m = number(o + m, id[which]) - o; }
            o[m++] = '\n';
            while (i < n && b[i++] != '\n') {}
        } else
            do o[m++] = b[i]; while (b[i++] != '\n' && i < n);
    }
    CALL(write, copy, o, m);
    CALL(lseek, copy, 0, 0);
    CALL(close, fd);
    return copy;
}
static long peer_ids(long *a) {
    long r = CALL(getsockopt, a[0], a[1], a[2], a[3], a[4]);
    if (r || !g_who || *(u32 *)a[4] < sizeof(struct ucred)) return r;
    struct ucred *c = (void *)a[3];
    if (c->uid != g_host_uid) return 0; /* not of the guest */
    find_ids(c->pid, &c->uid, &c->gid);
    if (c->pid && (u32)c->pid == g_who[0].uid) c->pid = 1; /* init, which knows its own requests by that */
    return 0;
}
static void set_ids(unsigned *id, long r, long e, long s) {
    if ((int)r != -1) id[0] = r;
    if ((int)e != -1) id[1] = e;
    if ((int)s != -1) id[2] = s;
}
/* All files belong to the app. Whom the guest gave them to is written beside them; without that they are root's. */
#define OWNER "user.droidbox.owner"
static void self_fd(char *p, int fd) { memcpy(p, "/proc/self/fd/", 14); number(p + 14, (unsigned)fd); }
static void owner(u32 *uid_gid, u32 mode, const char *path, int fd, int follow) {
    u32 o[2] = {0, 0};
    if (uid_gid[0] != g_host_uid) return;
    const char *rest;
    u32 pid = path ? process_of(path, &rest) : 0;
    if (pid) { find_ids(pid, uid_gid, uid_gid + 1); return; }
    if ((mode & 0170000) == 0100000 || (mode & 0170000) == 0040000) {
        long n = path ? dbx_call(follow ? __NR_getxattr : __NR_lgetxattr, (long)path, (long)OWNER, (long)o, sizeof(o), 0, 0)
                      : CALL(fgetxattr, fd, OWNER, o, sizeof(o));
        if (n != sizeof(o)) o[0] = o[1] = 0;
    }
    uid_gid[0] = o[0];
    uid_gid[1] = o[1];
}
static void stat_owner(char *st, const char *path, int fd, int follow) {
    owner((u32 *)(st + offsetof(struct stat, st_uid)), *(u32 *)(st + offsetof(struct stat, st_mode)), path, fd, follow);
}
static long give_file(const char *path, u32 uid, u32 gid) {
    u32 o[2] = {0, 0};
    if (CALL(lgetxattr, path, OWNER, o, sizeof(o)) != sizeof(o)) o[0] = o[1] = 0;
    if (uid == o[0] && gid == o[1]) return 0;
    if (uid != -1u) o[0] = uid;
    if (gid != -1u) o[1] = gid;
    CALL(lsetxattr, path, OWNER, o, sizeof(o), 0); /* links, devices and sockets cannot have one: then it stays root's */
    return 0;
}
static __attribute__((noinline)) long give_path(long *a) {
    char out[PATH];
    if (!*(char *)a[1] && (a[4] & AT_EMPTY_PATH)) self_fd(out, a[0]);
    else { int bad = translate(a[0], (char *)a[1], a[4] & AT_SYMLINK_NOFOLLOW ? NOFOLLOW : 0, out, NULL); if (bad) return bad; }
    long there = CALL(faccessat, AT_FDCWD, out, 0);
    return there == -ENOENT ? there : give_file(out, a[2], a[3]);
}
/* The guest's own attributes are kept; those of the system (SELinux, capabilities) are not possible here */
static __attribute__((noinline)) long attribute_call(long nr, long *a, int by_fd, int stay, long without) {
    char out[PATH];
    if (!starts((char *)a[1], "user.")) return without;
    if (!by_fd) { int bad = translate(AT_FDCWD, (char *)a[0], stay ? NOFOLLOW : 0, out, NULL); if (bad) return bad; a[0] = (long)out; }
    return dbx_call(nr, a[0], a[1], a[2], a[3], a[4], 0);
}

/* Names of sockets outside of the file system are shared with the phone, whose own programs use the same ones:
   the guest's get this in front, one per root folder. */
#define TAG_SIZE 5
static const char *name_tag(void) {
    static char t[TAG_SIZE] = "db";
    if (!t[2]) {
        u32 h = 5381;
        for (const char *p = g_root; *p; p++) h = h * 33 + *p;
        for (int i = 3; i < 5; i++) t[i] = 'a' + (h >> i * 5) % 26;
        t[2] = 'a' + h % 26;
    }
    return t;
}
static int tagged_name(const char *n) {
    for (int i = 0; i < TAG_SIZE; i++) if (n[i] != name_tag()[i]) return 0;
    return 1;
}
/* A Unix socket's name for the phone. Returns its size. */
static __attribute__((noinline)) long host_name(const struct sockaddr_un *a, long size, struct sockaddr_un *b) {
    char path[UNIX_PATH_MAX + 1], out[PATH];
    size_t n = size - offsetof(struct sockaddr_un, sun_path);
    if (n > UNIX_PATH_MAX) return -EINVAL;
    if (!a->sun_path[0]) {
        size_t tag = n + TAG_SIZE <= UNIX_PATH_MAX ? TAG_SIZE : 0;
        b->sun_family = AF_UNIX;
        b->sun_path[0] = 0;
        memcpy(b->sun_path + 1, name_tag(), tag);
        memcpy(b->sun_path + 1 + tag, a->sun_path + 1, n - 1);
        return size + tag;
    }
    memcpy(path, a->sun_path, n);
    path[n] = 0;
    int bad = translate(AT_FDCWD, path, 0, out, NULL);
    if (bad) return bad;
    n = len(out);
    if (n >= sizeof(b->sun_path)) return -ENAMETOOLONG;
    b->sun_family = AF_UNIX;
    memcpy(b->sun_path, out, n + 1);
    return offsetof(struct sockaddr_un, sun_path) + n + 1;
}
static long socket_call(long nr, long fd, const struct sockaddr_un *a, long size) {
    if (size >= 2 && a->sun_family == AF_NETLINK) {
        long r = dbx_call(nr, fd, (long)a, size, 0, 0, 0);
        return r == -EINVAL || r == -EPERM || r == -EACCES ? 0 : r; /* a silent one, or a group that is closed to apps */
    }
    int six = a->sun_family == AF_INET6;
    if (nr == __NR_bind && (six || a->sun_family == AF_INET) && size >= (six ? 28 : 16) && size <= 28 && ends(g_exe, "/bin/adbd")) {
        /* whoever reaches adb controls the guest: only the phone itself, not its network */
        unsigned char b[28], *ip = b + (six ? 20 : 4);
        memcpy(b, a, size);
        if (six) b[18] = b[19] = 0xff; /* ::ffff:127.0.0.1 */
        ip[0] = 127; ip[1] = ip[2] = 0; ip[3] = 1;
        /* As root it also wants port 5037 and ends without it, but an adb of the host may have that. Nobody uses it: any port does. */
        if (b[2] == 5037 >> 8 && b[3] == (5037 & 255)) b[2] = b[3] = 0;
        return dbx_call(nr, fd, (long)b, size, 0, 0, 0);
    }
    if (size <= 3 || a->sun_family != AF_UNIX || (a->sun_path[0] && a->sun_path[0] != '/')) return dbx_call(nr, fd, (long)a, size, 0, 0, 0);
    struct sockaddr_un b;
    long n = host_name(a, size, &b);
    return n < 0 ? n : dbx_call(nr, fd, (long)&b, n, 0, 0, 0);
}
/* A phone lets apps have few kinds of netlink. For the others there is a socket on which nothing happens, except that each
 * request is answered as the kernel does for programs without privileges. Only programs that have one pay for looking at
 * what is sent: they get one more filter. */
static void watch_sends(void) {
    static int done;
    if (__atomic_exchange_n(&done, 1, __ATOMIC_RELAXED)) return;
    unsigned long ip = (unsigned long)dbx_after_call;
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_sendmsg, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_writev, 1, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_sendto, 0, 4),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)ip, 0, 1), /* the lower half is enough to know the engine by */
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog p = {NELEM(f), f};
    CALL(seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &p);
}
static long new_socket(long *a) {
    int rules = a[0] == AF_NETLINK && a[2] == 0 /* NETLINK_ROUTE */ && same(g_exe, "/system/bin/netd"); /* it would only be refused */
    long r = rules ? -EPERM : CALL(socket, a[0], a[1], a[2]);
    if (a[0] != AF_NETLINK || (r != -EACCES && r != -EPERM)) return r;
    r = CALL(socket, AF_UNIX, SOCK_DGRAM | (a[1] & (SOCK_CLOEXEC | SOCK_NONBLOCK)), 0);
    if (FAILED(r)) return r;
    struct sockaddr_un any = {.sun_family = AF_UNIX};
    CALL(bind, r, &any, sizeof(any.sun_family)); /* the kernel gives it a name of 6 bytes */
    watch_sends();
    return r;
}
static __attribute__((noinline)) long send_call(long nr, long *a) {
    const struct sockaddr_un *to = nr == __NR_sendto ? (void *)a[4] : NULL;
    if (to && a[5] > 3 && to->sun_family == AF_UNIX && (!to->sun_path[0] || to->sun_path[0] == '/')) {
        struct sockaddr_un b;
        long n = host_name(to, a[5], &b);
        return n < 0 ? n : dbx_call(nr, a[0], a[1], a[2], a[3], (long)&b, n);
    }
    long r = dbx_call(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (r != -EINVAL && r != -ENOTCONN) return r;
    struct sockaddr_un me;
    u32 n = sizeof(me);
    if (CALL(getsockname, a[0], &me, &n) || me.sun_family != AF_UNIX || n != 8 || me.sun_path[0]) return r;
    struct iovec one = {(void *)a[1], a[2]}, *v = &one;
    size_t parts = 1, all = 0, got = 0;
    if (nr == __NR_writev) { v = (void *)a[1]; parts = a[2]; }
    if (nr == __NR_sendmsg) { struct msghdr *m = (void *)a[1]; v = m->msg_iov; parts = m->msg_iovlen; }
    struct { struct nlmsghdr h; int error; struct nlmsghdr of; } reply = {.error = -EPERM};
    for (size_t i = 0; i < parts; all += v[i++].iov_len)
        for (size_t j = 0; j < v[i].iov_len && got < sizeof(reply.of); j++) ((char *)&reply.of)[got++] = ((char *)v[i].iov_base)[j];
    if (got < sizeof(reply.of)) return all;
    if (reply.of.nlmsg_type < 256) reply.error = 0; /* routes and rules: the phone's are used, whatever netd makes of them */
    reply.h = (struct nlmsghdr){sizeof(reply), NLMSG_ERROR, 0, reply.of.nlmsg_seq, reply.of.nlmsg_pid};
    CALL(sendto, a[0], &reply, sizeof(reply), MSG_DONTWAIT | MSG_NOSIGNAL, &me, n);
    return all;
}
/* The names of sockets, as the guest gave them */
static long socket_name_call(long nr, long *a) {
    struct sockaddr_un b;
    u32 *size = (u32 *)a[2], n = sizeof(b);
    char p[sizeof(b.sun_path) + 1];
    long r = dbx_call(nr, a[0], (long)&b, (long)&n, 0, 0, 0);
    size_t tagged = offsetof(struct sockaddr_un, sun_path) + 1 + TAG_SIZE;
    if (!r && b.sun_family == AF_UNIX && n >= tagged && n <= sizeof(b) && !b.sun_path[0] && tagged_name(b.sun_path + 1)) {
        n -= TAG_SIZE;
        for (size_t i = 1; i < n - offsetof(struct sockaddr_un, sun_path); i++) b.sun_path[i] = b.sun_path[i + TAG_SIZE];
        memcpy((void *)a[1], &b, n < *size ? n : *size);
        *size = n;
        return 0;
    }
    if (r || b.sun_family != AF_UNIX || n <= 3 || n > sizeof(b) || b.sun_path[0] != '/') return dbx_call(nr, a[0], a[1], a[2], 0, 0, 0);
    size_t l = n - offsetof(struct sockaddr_un, sun_path);
    memcpy(p, b.sun_path, l);
    p[l] = 0;
    l = guest_path(p, len(p));
    p[l] = 0;
    memcpy(b.sun_path, p, l + 1);
    n = offsetof(struct sockaddr_un, sun_path) + l + 1;
    memcpy((void *)a[1], &b, n < *size ? n : *size);
    *size = n;
    return 0;
}
static __attribute__((noinline)) long two_paths(long nr, long *a) {
    char x[PATH], y[PATH];
    int bad = translate(a[0], (char *)a[1], NOFOLLOW, x, NULL);
    if (!bad) bad = translate(a[2], (char *)a[3], NOFOLLOW, y, NULL);
    return bad ? bad : dbx_call(nr, AT_FDCWD, (long)x, AT_FDCWD, (long)y, a[4], 0);
}
/* mount is a privilege. A folder shown at a second, still empty place can be a link there; other mounts do nothing */
static __attribute__((noinline)) long mount_call(const long *a) {
    char from[PATH], at[PATH], g_from[PATH], g_at[PATH];
    struct stat st;
    if ((a[3] & (MS_BIND | MS_REMOUNT)) != MS_BIND || !a[0] || !a[1]) return 0;
    if (translate(AT_FDCWD, (char *)a[0], 0, from, g_from) || translate(AT_FDCWD, (char *)a[1], NOFOLLOW, at, g_at)) return 0;
    if (in(g_from, g_at) || in(g_at, g_from) || CALL(newfstatat, AT_FDCWD, from, &st, 0) || !S_ISDIR(st.st_mode)) return 0;
    if (!CALL(unlinkat, AT_FDCWD, at, AT_REMOVEDIR)) CALL(symlinkat, g_from, AT_FDCWD, at);
    return 0;
}
static __attribute__((noinline)) long read_link(long *a) {
    char host[PATH], g[PATH], to[PATH];
    int bad = translate(a[0], (char *)a[1], NOFOLLOW, host, g);
    if (bad) return bad;
    long n;
    if (same(g, "/proc/self/exe")) memcpy(to, g_exe, n = len(g_exe));
    else {
        n = CALL(readlinkat, AT_FDCWD, host, to, PATH - 1);
        if (n < 0) return n;
        if (starts(g, "/proc/")) n = guest_path(to, n);
    }
    if (n > a[3]) n = a[3];
    memcpy((void *)a[2], to, n);
    return n;
}
static __attribute__((noinline)) long path_call(const struct path_call *c, long *a) {
    const char *path = (char *)a[(int)c->path];
    int follow = c->follow == FOLLOW, flags = c->follow == FLAGS ? a[(int)c->flags] : 0;
    if (c->follow == FLAGS)
        follow = c->nr == __NR_openat ? !(flags & O_NOFOLLOW) && (flags & (O_CREAT | O_EXCL)) != (O_CREAT | O_EXCL)
                                      : !(flags & AT_SYMLINK_NOFOLLOW);
    if (path && (*path || !(flags & AT_EMPTY_PATH) || c->nr == __NR_openat)) {
        char out[PATH], g[PATH];
        int bad = translate(c->dir < 0 ? AT_FDCWD : a[(int)c->dir], path, follow ? 0 : NOFOLLOW, out, g), ctx;
        if (bad) return bad;
        if (c->nr == __NR_openat && (ctx = binder_context(g)) >= 0) return binder_open(ctx, flags);
        a[(int)c->path] = (long)out;
        if (c->dir >= 0) a[(int)c->dir] = AT_FDCWD;
        if (c->nr == __NR_mknodat && ((a[2] & 0170000) == 0020000 || (a[2] & 0170000) == 0060000)) a[2] = 0100000 | (a[2] & 0777), a[3] = 0;
        int made = g_id[1] && (c->nr == __NR_mkdirat || (c->nr == __NR_openat && (flags & O_CREAT))) && (starts(g, "/data/") || starts(g, SHARED "/")) &&
                   CALL(faccessat, AT_FDCWD, out, 0) == -ENOENT;
        if (c->nr == __NR_openat && same(g, "/proc/pressure/memory")) { /* apps may not watch it: a pipe that stays silent */
            memcpy(out, g_root, g_root_len);
            memcpy(out + g_root_len, "/dev/.pressure", 15);
            CALL(mknodat, AT_FDCWD, out, 0010600, 0);
            a[2] = O_RDWR | (flags & O_CLOEXEC);
        }
        if (c->nr == __NR_openat && starts(g, "/sys/") && ends(g, "/trace_marker")) return -EACCES; /* apps can open it, but zygote cannot look at what it is */
        long r = dbx_call(c->nr, a[0], a[1], a[2], a[3], a[4], a[5]);
        if ((r == -EACCES || r == -EPERM) && of_host(g) && g_root_len + len(g) < PATH) { /* closed to apps: the guest may have one of its own */
            memcpy(out, g_root, g_root_len);
            memcpy(out + g_root_len, g, len(g) + 1);
            long own = dbx_call(c->nr, a[0], a[1], a[2], a[3], a[4], a[5]);
            if (own != -ENOENT && own != -ENOTDIR) r = own;
        }
        const char *rest;
        if (r >= 0 && c->nr == __NR_openat && !(flags & O_ACCMODE)) { u32 pid = process_of(g, &rest); if (pid && same(rest, "/status")) return guest_status(pid, r, flags); }
        if (r >= 0 && made) give_file(out, g_id[1], g_id[4]);
        if (r == -EEXIST && c->nr == __NR_symlinkat && same(g, "/data/user/0")) r = 0; /* zygote made a new /data, or thinks so: mounts do nothing */
        if (!r && c->nr == __NR_newfstatat) stat_owner((char *)a[2], out, 0, follow);
        if (!r && c->nr == __NR_statx) owner((u32 *)(a[4] + 20), *(unsigned short *)(a[4] + 28), out, 0, follow);
        return r;
    }
    long r = dbx_call(c->nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (!r && c->nr == __NR_newfstatat) stat_owner((char *)a[2], NULL, a[0], 0);
    if (!r && c->nr == __NR_statx) owner((u32 *)(a[4] + 20), *(unsigned short *)(a[4] + 28), NULL, a[0], 0);
    return r;
}

/* Android 11's codecs take their buffers from /dev/ion, which newer kernels no longer have. Here that is an empty file,
   and a buffer is ordinary shared memory. */
static long ion_ioctl(long *a) {
    struct { u64 size; u32 heaps, flags, fd, unused; } *new = (void *)a[2];
    struct { u32 count, unused; u64 heaps, unused2; } *query = (void *)a[2];
    if ((u32)a[1] == _IOWR('I', 0, *new)) {
        long fd = CALL(memfd_create, "ion", MFD_CLOEXEC);
        if (fd < 0) return fd;
        long bad = CALL(ftruncate, fd, (new->size + 4095) & ~4095ul);
        if (bad) { CALL(close, fd); return bad; }
        new->fd = fd;
        return 0;
    }
    if ((u32)a[1] == _IOWR('I', 8, *query)) {
        struct { char name[32]; u32 type, id, unused[3]; } *heap = (void *)query->heaps;
        if (heap && query->count) { memset(heap, 0, sizeof(*heap)); memcpy(heap->name, "ion_system_heap", 16); }
        query->count = 1;
        return 0;
    }
    if ((u32)a[1] == _IOWR('I', 1, int)) return -ENOTTY; /* only the oldest kind has it, which is how it is told apart */
    return CALL(ioctl, a[0], a[1], a[2]);
}

/* A folder's flags and quota number, which Android sets on what it makes in the shared storage. Many phones forbid an app these
   calls, and Android then gives its apps no folder there. Nothing here needs them: there they look unset, and setting them works. */
static long folder_ioctl(long *a) {
    long r = CALL(ioctl, a[0], a[1], a[2]);
    if (r != -EACCES && r != -EPERM) return r;
    switch ((u32)a[1]) {
    case _IOR('X', 31, char[28]): memset((void *)a[2], 0, 28); return 0;
    case _IOR('f', 1, long): *(u32 *)a[2] = 0; return 0;
    case _IOW('X', 32, char[28]): case _IOW('f', 2, long): return 0;
    }
    return r;
}

static long signal_action(long *a) {
    const struct k_sigaction *new = (void *)a[1];
    if (a[0] == SIGSYS) { if (a[2]) memset((void *)a[2], 0, sizeof(*new)); return 0; }
    struct k_sigaction s;
    if (new) { s = *new; s.mask &= ~SYSBIT; }
    return CALL(rt_sigaction, a[0], new ? &s : 0, a[2], a[3]);
}

/* A guest's signal handler makes calls that end up in ours, on the same stack: the 16 KB that Android gives a thread for
   its signal handlers do not hold both. Each gets a larger one, of which only what is used takes memory. What the
   thread asked for is kept at its lower end. Returning from our handler sets the stack that UC names. */
#define SIGNAL_STACK (96 * 1024)
#define SIGNAL_STACK_MARK 0x6b63617453786264ul
struct own_stack { unsigned long mark; stack_t asked; };
static long signal_stack(const stack_t *new, stack_t *old, ucontext_t *uc) {
    stack_t now = uc->uc_stack, want = {0};
    unsigned long at = uc->uc_mcontext.
#if defined(__x86_64__)
        gregs[REG_RSP];
#else
        sp;
#endif
    int on = !(now.ss_flags & SS_DISABLE) && at - (unsigned long)now.ss_sp < now.ss_size;
    struct own_stack *own = !(now.ss_flags & SS_DISABLE) && now.ss_size == SIGNAL_STACK ? now.ss_sp : NULL;
    if (own && own->mark != SIGNAL_STACK_MARK) own = NULL;
    if (new) want = *new; /* both may be the same */
    if (old) {
        *old = own ? own->asked : now;
        old->ss_flags = (old->ss_flags & ~SS_ONSTACK) | (on ? SS_ONSTACK : 0);
    }
    if (!new) return 0;
    if (on) return -EPERM;
    if (want.ss_flags & SS_DISABLE) want = (stack_t){.ss_flags = SS_DISABLE};
    else if (want.ss_size < 2048) return -ENOMEM;
    else if (want.ss_size < SIGNAL_STACK) {
        long m = CALL(mmap, 0, SIGNAL_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (FAILED(m)) return m;
        *(struct own_stack *)m = (struct own_stack){SIGNAL_STACK_MARK, want};
        want.ss_sp = (void *)m;
        want.ss_size = SIGNAL_STACK;
    }
    uc->uc_stack = want;
    if (own) CALL(munmap, own, SIGNAL_STACK);
    return 0;
}

static long handle(long nr, long *a, ucontext_t *uc) {
    for (size_t i = 0; i < NELEM(g_path_calls); i++) if (g_path_calls[i].nr == nr) return path_call(&g_path_calls[i], a);
    for (size_t i = 0; i < NELEM(g_ignored); i++) if (g_ignored[i] == nr) return 0;
    for (size_t i = 0; i < NELEM(g_tried); i++) if (g_tried[i] == nr) {
        long r = dbx_call(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
        return r == -EPERM || r == -EACCES ? 0 : r;
    }
    switch (nr) {
    case __NR_prctl: return 0;
    case __NR_sigaltstack: return signal_stack((void *)a[0], (void *)a[1], uc);
    case __NR_mount: return mount_call(a);
    case __NR_rt_sigaction: return signal_action(a);
    case __NR_rt_sigprocmask: { /* on return from this handler the mask is the saved one: change that */
        unsigned long *m = (unsigned long *)&uc->uc_sigmask, old = *m, s;
        if (a[1]) {
            s = *(unsigned long *)a[1];
            if (a[0] == SIG_BLOCK) *m |= s; else if (a[0] == SIG_UNBLOCK) *m &= ~s; else if (a[0] == SIG_SETMASK) *m = s; else return -EINVAL;
            *m &= ~SYSBIT;
        }
        if (a[2]) *(unsigned long *)a[2] = old;
        return 0;
    }
    case __NR_fstat: {
        long r = CALL(fstat, a[0], a[1]);
        if (!r) stat_owner((char *)a[1], NULL, a[0], 0);
        return r;
    }
    case __NR_fchownat: return give_path(a);
    case __NR_fchown: { u32 o[2] = {0, 0}; long n = CALL(fgetxattr, a[0], OWNER, o, sizeof(o));
        if (n != sizeof(o)) o[0] = o[1] = 0;
        if ((int)a[1] != -1) o[0] = a[1];
        if ((int)a[2] != -1) o[1] = a[2];
        CALL(fsetxattr, a[0], OWNER, o, sizeof(o), 0);
        return 0; }
    case __NR_reboot: /* first only turns ctrl-alt-del off */
        if (a[2]) CALL(exit_group, 0);
        return 0;
    case __NR_readlinkat: return read_link(a);
    case __NR_getcwd: {
        char p[PATH];
        long n = CALL(getcwd, p, PATH);
        if (n < 0) return n;
        n = guest_path(p, n - 1);
        if (n + 1 > a[1]) return -ERANGE;
        p[n] = 0;
        memcpy((void *)a[0], p, n + 1);
        return n + 1;
    }
    case __NR_execve: return guest_exec(AT_FDCWD, (char *)a[0], (char **)a[1], (char **)a[2]);
    case __NR_execveat: return guest_exec(a[0], (char *)a[1], (char **)a[2], (char **)a[3]);
    case __NR_renameat: a[4] = 0; return two_paths(__NR_renameat, a);
    case __NR_renameat2: case __NR_linkat: return two_paths(nr, a);
    case __NR_mmap: return binder_mmap(a);
    case __NR_ioctl:
        switch (a[1] >> 8 & 0xff) {
        case 'I': return ion_ioctl(a);
        case 'X': case 'f': return folder_ioctl(a);
        }
        return binder_ioctl(a);
    case __NR_sendmsg: case __NR_sendto: case __NR_writev: return send_call(nr, a);
    case __NR_socket: return new_socket(a);
    case __NR_bind: case __NR_connect: return socket_call(nr, a[0], (void *)a[1], a[2]);
    case __NR_getsockname: case __NR_getpeername: return socket_name_call(nr, a);
    case __NR_getsockopt: return peer_ids(a);
    case __NR_getuid: return g_id[0];
    case __NR_geteuid: return g_id[1];
    case __NR_getgid: return g_id[3];
    case __NR_getegid: return g_id[4];
    case __NR_getresuid: case __NR_getresgid:
        for (int i = 0; i < 3; i++) *(unsigned *)a[i] = g_id[i + (nr == __NR_getresgid ? 3 : 0)];
        return 0;
    case __NR_setuid: set_ids(g_id, a[0], a[0], a[0]); tell_ids(); return 0;
    case __NR_setgid: set_ids(g_id + 3, a[0], a[0], a[0]); tell_ids(); return 0;
    case __NR_setreuid: set_ids(g_id, a[0], a[1], a[1]); tell_ids(); return 0;
    case __NR_setregid: set_ids(g_id + 3, a[0], a[1], a[1]); tell_ids(); return 0;
    case __NR_setresuid: set_ids(g_id, a[0], a[1], a[2]); tell_ids(); return 0;
    case __NR_setresgid: set_ids(g_id + 3, a[0], a[1], a[2]); tell_ids(); return 0;
    case __NR_setfsuid: return g_id[1];
    case __NR_setfsgid: return g_id[4];
    case __NR_capget: /* everything, for the guest's root and its system server, which checks that it may block suspend */
        if (a[1]) { unsigned v = g_id[1] && g_id[1] != 1000 ? 0 : -1u, *d = (void *)a[1]; for (int i = 0; i < 6; i++) d[i] = v; }
        return 0;
    case __NR_timerfd_create: /* clocks that wake the phone need a privilege: the same ones without that */
        return dbx_call(nr, a[0] == CLOCK_BOOTTIME_ALARM ? CLOCK_BOOTTIME : a[0] == CLOCK_REALTIME_ALARM ? CLOCK_REALTIME : a[0], a[1], 0, 0, 0, 0);
    case __NR_getxattr: case __NR_lgetxattr: case __NR_fgetxattr: return attribute_call(nr, a, nr == __NR_fgetxattr, nr == __NR_lgetxattr, -ENODATA);
    case __NR_setxattr: case __NR_lsetxattr: case __NR_fsetxattr: return attribute_call(nr, a, nr == __NR_fsetxattr, nr == __NR_lsetxattr, 0);
    }
    return -ENOSYS; /* what the phone does not let apps do */
}

static void on_call(int sig, siginfo_t *si, void *context) {
    (void)sig;
    ucontext_t *uc = context;
    if (si->si_code != 1 /* SYS_SECCOMP */) return;
    long a[6] = ARGS(uc);
    RESULT(uc) = handle(si->si_syscall, a, uc);
}

/* Once per guest; it stays through fork and exec. */
static void install_filter(void) {
    static struct sock_filter f[320];
    unsigned n = 0;
    unsigned long ip = (unsigned long)dbx_after_call;
#define ADD(...) f[n++] = (struct sock_filter)__VA_ARGS__
#define FIELD(x) offsetof(struct seccomp_data, x)
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(arch)));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT, 1, 0));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(instruction_pointer)));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)ip, 0, 3));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(instruction_pointer) + 4));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)(ip >> 32), 0, 1));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(nr)));
#define TRAP(k) do { ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (k), 0, 1)); ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP)); } while (0)
    for (size_t i = 0; i < NELEM(g_path_calls); i++) TRAP(g_path_calls[i].nr);
    for (size_t i = 0; i < NELEM(g_ignored); i++) TRAP(g_ignored[i]);
    for (size_t i = 0; i < NELEM(g_other); i++) TRAP(g_other[i]);
    for (size_t i = 0; i < NELEM(g_tried); i++) TRAP(g_tried[i]);
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_prctl, 0, 2 * NELEM(g_prctl) + 2));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(args[0])));
    for (size_t i = 0; i < NELEM(g_prctl); i++) TRAP(g_prctl[i]);
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    /* Who is on the other end of a socket */
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_getsockopt, 0, 6));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(args[1])));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SOL_SOCKET, 0, 3));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(args[2])));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SO_PEERCRED, 0, 1));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    /* Marks on packets are for rules of a network that is the phone's: done */
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_setsockopt, 0, 6));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(args[1])));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SOL_SOCKET, 0, 3));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(args[2])));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SO_MARK, 0, 1));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | 0));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    /* What is sent to a name, which may be a path */
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_sendto, 0, 4));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(args[4])));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    /* Binder, ion and folder_ioctl(): their ioctls, and the kind of mmap that only its library does */
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_ioctl, 0, 7));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(args[1])));
    ADD(BPF_STMT(BPF_ALU | BPF_AND | BPF_K, 0xff00));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 'b' << 8, 3, 0));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 'X' << 8, 2, 0));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 'f' << 8, 1, 0));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 'I' << 8, 0, 6));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_mmap, 0, 4));
    ADD(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, FIELD(args[3])));
    ADD(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, MAP_PRIVATE | MAP_NORESERVE, 0, 2));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP));
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)); /* not reached */
    ADD(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    struct sock_fprog p = {n, f};
    CALL(prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    if (CALL(prctl, PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p)) die("the filter was refused", "");
}

static void copy(char *to, const char *from, size_t size) {
    size_t n = len(from);
    if (n >= size) die("too long:", from);
    memcpy(to, from, n + 1);
}

__attribute__((used)) _Noreturn void begin(unsigned long *sp) {
    long argc = *sp;
    char **argv = (char **)(sp + 1);
    if (argc < 5) die("usage: engine 0 ROOT PROGRAM ARGV0 [ARGS...]", "");
    int first = argv[1][0] == '0', skip = first ? 4 : 5;
    copy(g_engine, argv[0], sizeof(g_engine));
    copy(g_root, argv[2], sizeof(g_root));
    g_root_len = len(g_root);
    static char link[PATH];
    copy(link, g_root, 256);
    memcpy(link + g_root_len, "/dev/droidbox/downloads", 24); /* a link that the app makes */
    long l = CALL(readlinkat, AT_FDCWD, link, g_downloads, sizeof(g_downloads) - 1);
    /* a name can only get shorter where the guest's is put in its place; see guest_path */
    g_downloads_len = l >= (long)sizeof(DOWNLOADS) - 1 ? (size_t)l : 0;
    g_downloads[g_downloads_len] = 0;
    g_host_uid = CALL(getuid);
    if (!first) {
        const char *p = argv[3];
        for (int i = 0; i < 6; i++, p++) for (g_id[i] = 0; *p >= '0' && *p <= '9'; p++) g_id[i] = g_id[i] * 10 + *p - '0';
    }
    const char *program = argv[skip - 1];

    static struct k_sigaction s;
    s = (struct k_sigaction){on_call, SA_SIGINFO | 0x04000000 /* SA_RESTORER */ | SA_NODEFER, dbx_restorer, 0};
    unsigned long bit = SYSBIT;
    CALL(rt_sigaction, SIGSYS, &s, 0, 8);
    CALL(rt_sigprocmask, SIG_UNBLOCK, &bit, 0, 8);
    g_init = first && same(program, "/system/bin/init");
    open_ids();
    if (first) {
        if (g_init) CALL(prctl, PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0); /* a phone has no process namespaces for apps: orphans go to the guest's init */
        binder_start();
        install_filter();
        CALL(chdir, g_root);
    }
    static char host[PATH];
    static struct loaded prog, linker;
    int bad = translate(AT_FDCWD, program, 0, host, g_exe);
    if (bad || (bad = load(host, &prog))) die("cannot run", program);
    unsigned long entry = prog.entry;
    if (prog.interp[0]) {
        bad = translate(AT_FDCWD, prog.interp, 0, host, NULL);
        if (bad || (bad = load(host, &linker))) die("cannot load", prog.interp);
        entry = linker.entry;
    }
    /* The stack as the kernel would have made it: our own arguments go, the rest moves so that it stays aligned. */
    unsigned long *end = sp + 1 + argc + 1;
    while (*end++) {}
    Elf64_auxv_t *aux = (void *)end;
    for (; aux->a_type != AT_NULL; aux++) switch (aux->a_type) {
        case AT_PHDR: aux->a_un.a_val = prog.phdr; break;
        case AT_PHNUM: aux->a_un.a_val = prog.phnum; break;
        case AT_ENTRY: aux->a_un.a_val = prog.entry; break;
        case AT_BASE: aux->a_un.a_val = linker.base; break;
        case AT_EXECFN: aux->a_un.a_val = (unsigned long)g_exe; break;
        case AT_UID: aux->a_un.a_val = g_id[0]; break;
        case AT_EUID: aux->a_un.a_val = g_id[1]; break;
        case AT_GID: aux->a_un.a_val = g_id[3]; break;
        case AT_EGID: aux->a_un.a_val = g_id[4]; break;
    }
    unsigned long *last = (unsigned long *)(aux + 1), *to = sp + (skip & ~1);
    /* argc and argv move by SKIP, all by an even number of words */
    if (skip & 1) { /* everything after argv[skip-1] moves down by one word */
        to = sp + skip - 1;
        for (unsigned long *p = sp + 1 + skip, *q = to + 1; p < last; ) *q++ = *p++;
    } else to = sp + skip;
    *to = argc - skip;
    jump(entry, to);
}
