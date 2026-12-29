/* Preloaded into vold: stands in for what Android expects of its own /data partition.
 *
 * - App folders on shared storage get a "project id" for counting space. btrfs, and ext4 or xfs without that
 *   feature, refuse it, and then no app gets an external cache or files folder. Counting falls back to du.
 * - The size of the storage is the size of a disk in /sys/block. /data is a folder of the host, so the size of its
 *   file system is given instead, for the made-up disk that the fstab names.
 * - Shared storage is bound to where the media provider reads it, without what is mounted inside. The host's
 *   Download folder is mounted inside. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))
#define SIZE_FILE "/sys/block/droidbox-data/size"

EXPORT int ioctl(int fd, int request, ...) {
    static int (*next)(int, int, ...);
    if (!next) next = dlsym(RTLD_NEXT, "ioctl");
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    int r = next(fd, request, arg);
    if (r == 0 || (errno != EOPNOTSUPP && errno != ENOTTY && errno != EINVAL)) return r;
    switch ((unsigned)request) {
    case (unsigned)FS_IOC_FSGETXATTR: memset(arg, 0, sizeof(struct fsxattr)); return 0;
    case (unsigned)FS_IOC_FSSETXATTR: return 0;
    case (unsigned)FS_IOC_SETFLAGS: return *(unsigned *)arg & FS_PROJINHERIT_FL ? 0 : r; /* new files get it too */
    default: return r;
    }
}

static int size_file(void) {
    struct statvfs s;
    if (statvfs("/data", &s)) return -1;
    int fd = memfd_create("size", MFD_CLOEXEC);
    if (fd < 0) return -1;
    dprintf(fd, "%llu\n", (unsigned long long)s.f_blocks * s.f_frsize / 512);
    lseek(fd, 0, SEEK_SET);
    return fd;
}

EXPORT int __open_2(const char *path, int flags) {
    static int (*next)(const char *, int);
    if (!next) next = dlsym(RTLD_NEXT, "__open_2");
    return strcmp(path, SIZE_FILE) ? next(path, flags) : size_file();
}

#undef open
EXPORT int open(const char *path, int flags, ...) {
    static int (*next)(const char *, int, ...);
    if (!next) next = dlsym(RTLD_NEXT, "open");
    va_list ap;
    va_start(ap, flags);
    int mode = flags & (O_CREAT | O_TMPFILE) ? va_arg(ap, int) : 0;
    va_end(ap);
    return strcmp(path, SIZE_FILE) ? next(path, flags, mode) : size_file();
}

EXPORT int mount(const char *source, const char *target, const char *type, unsigned long flags, const void *data) {
    static int (*next)(const char *, const char *, const char *, unsigned long, const void *);
    if (!next) next = dlsym(RTLD_NEXT, "mount");
    if (flags == MS_BIND && source && !strncmp(source, "/data/media", 11)) flags |= MS_REC;
    return next(source, target, type, flags, data);
}
