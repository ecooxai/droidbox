/* Finds the open file and the offset behind memory that a library mapped, so that another process can map it too.
 * For Vulkan drivers of phones that cannot export memory which the CPU sees. */
#pragma once
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <dirent.h>
#include <fcntl.h>

struct dbx_mapping {
    uint64_t offset, left; /* bytes from the address to the mapping's end */
    unsigned major, minor;
    unsigned long inode;
    int shared;
    char path[256];
};

static inline int dbx_find_mapping(const void *at, struct dbx_mapping *m) {
    FILE *f = fopen("/proc/self/maps", "re");
    char line[512];
    int found = 0;
    while (f && !found && fgets(line, sizeof(line), f)) {
        unsigned long from, to, offset, address = (unsigned long)at;
        char access[8];
        int n = 0;
        if (sscanf(line, "%lx-%lx %7s %lx %x:%x %lu %n", &from, &to, access, &offset, &m->major, &m->minor, &m->inode, &n) < 7 ||
            address < from || address >= to)
            continue;
        line[strcspn(line, "\n")] = 0;
        snprintf(m->path, sizeof(m->path), "%s", line + n);
        m->offset = offset + (address - from);
        m->left = to - address;
        m->shared = access[3] == 's';
        found = 1;
    }
    if (f) fclose(f);
    return found;
}

/* Is what FD shows at the mapping's offset the same memory? Only reads: somebody may be using it. */
static inline int dbx_same_memory(int fd, const struct dbx_mapping *m, const void *at) {
    struct stat s;
    if (fstat(fd, &s) || s.st_ino != m->inode || major(s.st_dev) != m->major || minor(s.st_dev) != m->minor) return 0;
    uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE), delta = m->offset & (page - 1);
    void *p = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)(m->offset - delta));
    if (p == MAP_FAILED) return 0;
    int same = !memcmp((char *)p + delta, at, page - delta < m->left ? page - delta : m->left);
    munmap(p, page);
    return same;
}

/* A new fd for the SIZE bytes at AT, and the offset, which need not be at a page's start; -1 when there is none. */
static inline int dbx_fd_of_memory(const void *at, uint64_t size, uint64_t *offset) {
    static _Atomic int last = -1; /* drivers use one file for everything */
    struct dbx_mapping m;
    if (!dbx_find_mapping(at, &m) || !m.shared || !m.inode || m.left < size) return -1;
    *offset = m.offset;
    int known = last;
    if (known >= 0 && dbx_same_memory(known, &m, at)) return fcntl(known, F_DUPFD_CLOEXEC, 0);
    DIR *d = opendir("/proc/self/fd");
    int fd = -1;
    for (struct dirent *e; d && fd < 0 && (e = readdir(d));) {
        int n = atoi(e->d_name);
        if (e->d_name[0] == '.' || n == dirfd(d) || !dbx_same_memory(n, &m, at)) continue;
        fd = fcntl(n, F_DUPFD_CLOEXEC, 0);
        last = n;
    }
    if (d) closedir(d);
    return fd;
}
