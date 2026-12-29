/* Preloaded into netd when the host is an Android phone.
 *
 * The host's netd has attached its programs to the root of all cgroups and allows none below them, so the guest's
 * cannot attach its own and would end itself. It is told that it worked. What is missing then in the guest: data
 * use per app and firewall rules per app. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <linux/bpf.h>
#include <stdarg.h>
#include <sys/syscall.h>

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
