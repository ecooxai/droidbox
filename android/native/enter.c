/* droidbox-enter: runs the guest Android on the kernel of the Android phone it is on. Needs root.
 *
 * usage: droidbox-enter ROOT_IMAGE DATA RUN_DIR [androidboot.NAME=VALUE...]
 *
 * What Docker does on Linux, for kernels as phones have them: no pid and no user namespaces. The guest therefore
 * sees the host's processes, and must be kept from restarting the host, changing its settings or its cgroups.
 * Ends when the guest's init ends; SIGTERM ends the guest. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/loop.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/statfs.h>
#include <sys/system_properties.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#define NAME "droidbox"
#define LINK "dbx0"
#define NET "10.213.77"
#define GUEST_ADB 5555

static void die(const char *what) {
    fprintf(stderr, "droidbox-enter: %s: %s\n", what, strerror(errno));
    exit(1);
}

static int put(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = write(fd, text, strlen(text));
    close(fd);
    return n < 0 ? -1 : 0;
}

/* Runs one of the host's own programs. */
__attribute__((format(printf, 1, 2))) static int run(const char *format, ...) {
    char c[512];
    va_list a;
    va_start(a, format);
    vsnprintf(c, sizeof(c), format, a);
    va_end(a);
    int s = system(c);
    return WIFEXITED(s) ? WEXITSTATUS(s) : -1;
}

/* --- cgroups: the guest gets a group of its own, which a cgroup namespace then shows as the root ------------- */

static const struct { const char *path, *v1; } g_cgroups[] = {
    {"/sys/fs/cgroup", NULL}, {"/dev/cpuctl", "cpu"}, {"/dev/cpuset", "cpuset"}, {"/dev/blkio", "blkio"},
};
#define CGROUPS (sizeof(g_cgroups) / sizeof(*g_cgroups))

static void copy_setting(const char *from_dir, const char *to_dir, const char *name) {
    char p[256], v[256] = "";
    snprintf(p, sizeof(p), "%s/%s", from_dir, name);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, v, sizeof(v) - 1);
    close(fd);
    snprintf(p, sizeof(p), "%s/%s", to_dir, name);
    if (n > 0) put(p, v);
}

static void join_cgroups(void) {
    for (size_t i = 0; i < CGROUPS; i++) {
        char d[128], p[160];
        snprintf(d, sizeof(d), "%s/" NAME, g_cgroups[i].path);
        if (mkdir(d, 0755) && errno != EEXIST) continue;
        /* A new cpuset has no processors and no memory; Android mounts it without the "cpuset." prefix. */
        if (g_cgroups[i].v1 && !strcmp(g_cgroups[i].v1, "cpuset")) {
            copy_setting(g_cgroups[i].path, d, "cpus");
            copy_setting(g_cgroups[i].path, d, "mems");
        }
        snprintf(p, sizeof(p), "%s/cgroup.procs", d);
        if (put(p, "0")) fprintf(stderr, "droidbox-enter: %s: %s\n", p, strerror(errno));
    }
}

/* Removes the empty groups below and including DIR. */
static void remove_groups(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        char p[PATH_MAX];
        if (e->d_type != DT_DIR || e->d_name[0] == '.') continue;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        remove_groups(p);
    }
    closedir(d);
    rmdir(dir);
}

/* Sends SIGKILL to all of a group's processes. Returns how many there were. */
static int kill_group(const char *dir) {
    char p[PATH_MAX];
    int n = 0;
    snprintf(p, sizeof(p), "%s/cgroup.procs", dir);
    FILE *f = fopen(p, "re");
    if (f) {
        for (int pid; fscanf(f, "%d", &pid) == 1;)
            if (pid > 1 && pid != getpid()) n++, kill(pid, SIGKILL);
        fclose(f);
    }
    DIR *d = opendir(dir);
    if (!d) return n;
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_type != DT_DIR || e->d_name[0] == '.') continue;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        n += kill_group(p);
    }
    closedir(d);
    return n;
}

static void end_guest(void) {
    char d[128];
    for (int round = 0; round < 50; round++) {
        int n = 0;
        for (size_t i = 0; i < CGROUPS; i++) {
            snprintf(d, sizeof(d), "%s/" NAME, g_cgroups[i].path);
            n += kill_group(d);
        }
        while (waitpid(-1, NULL, WNOHANG) > 0) {}
        if (!n) break;
        usleep(100000);
    }
    for (size_t i = 0; i < CGROUPS; i++) {
        snprintf(d, sizeof(d), "%s/" NAME, g_cgroups[i].path);
        remove_groups(d);
    }
}

/* --- network: a cable between host and guest, and address translation --------------------------------------- */

static void network_down(void) {
    run("ip link del " LINK " 2>/dev/null");
    run("while ip rule del pref 9000 2>/dev/null; do :; done; while ip rule del pref 9001 2>/dev/null; do :; done");
    run("iptables -w -D FORWARD -i " LINK " -j ACCEPT 2>/dev/null; iptables -w -D FORWARD -o " LINK " -j ACCEPT 2>/dev/null");
    run("iptables -w -t nat -D POSTROUTING -s " NET ".0/24 ! -o " LINK " -j MASQUERADE 2>/dev/null");
}

static void network_up(pid_t guest) {
    if (run("ip link add " LINK " type veth peer name eth0 netns %d && ip addr add " NET ".1/24 dev " LINK
            " && ip link set " LINK " up", guest)) {
        fprintf(stderr, "droidbox-enter: the guest has no network\n");
        return;
    }
    put("/proc/sys/net/ipv4/ip_forward", "1");
    /* Android keeps each network's routes in a table of its own; rule 31000 names the default network's. */
    run("ip rule add pref 9000 to " NET ".0/24 lookup main;"
        "t=$(ip rule | sed -n 's/^31000:.* lookup \\([^ ]*\\).*/\\1/p' | head -n1);"
        "ip rule add pref 9001 iif " LINK " lookup ${t:-main}");
    run("ip route replace " NET ".0/24 dev " LINK " table main");
    run("iptables -w -I FORWARD -i " LINK " -j ACCEPT; iptables -w -I FORWARD -o " LINK " -j ACCEPT;"
        "iptables -w -t nat -A POSTROUTING -s " NET ".0/24 ! -o " LINK " -j MASQUERADE");
}

/* adb of the guest, on the host's own 127.0.0.1 */
static int g_adb_port;
struct pair { int a, b; };
static void *relay(void *arg) {
    struct pair p = *(struct pair *)arg;
    free(arg);
    static _Thread_local char data[65536];
    struct pollfd f[2] = {{p.a, POLLIN, 0}, {p.b, POLLIN, 0}};
    for (int end = 0; !end && poll(f, 2, -1) >= 0;)
        for (int i = 0; i < 2 && !end; i++) {
            if (!f[i].revents) continue;
            ssize_t n = read(f[i].fd, data, sizeof(data));
            if (n <= 0) end = 1;
            for (ssize_t w, o = 0; !end && o < n; o += w)
                if ((w = write(f[!i].fd, data + o, n - o)) <= 0) end = 1;
        }
    close(p.a);
    close(p.b);
    return NULL;
}
/* Whoever reaches the guest's adb is root there. Only the phone's own adb (shell) and root may, not its apps. */
static int allowed(int fd) {
    struct sockaddr_in peer;
    socklen_t n = sizeof(peer);
    if (getpeername(fd, (struct sockaddr *)&peer, &n) || peer.sin_family != AF_INET) return 0;
    static const char *const tables[] = {"/proc/net/tcp", "/proc/net/tcp6"};
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(tables[i], "re");
        char line[512];
        while (f && fgets(line, sizeof(line), f)) {
            unsigned port, to, uid;
            if (sscanf(line, " %*d: %*[0-9A-Fa-f]:%x %*[0-9A-Fa-f]:%x %*x %*x:%*x %*x:%*x %*x %u", &port, &to, &uid) == 3 &&
                port == ntohs(peer.sin_port) && to == (unsigned)g_adb_port) {
                fclose(f);
                return uid == 0 || uid == 2000;
            }
        }
        if (f) fclose(f);
    }
    return 0;
}
static void *adb_thread(void *arg) {
    int s = (int)(intptr_t)arg;
    for (;;) {
        int a = accept4(s, NULL, NULL, SOCK_CLOEXEC);
        if (a < 0) { usleep(100000); continue; }
        if (!allowed(a)) { close(a); continue; }
        struct sockaddr_in g = {.sin_family = AF_INET, .sin_port = htons(GUEST_ADB)};
        inet_pton(AF_INET, NET ".2", &g.sin_addr);
        int b = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct pair *p = malloc(sizeof(*p));
        pthread_t t;
        if (b < 0 || !p || connect(b, (struct sockaddr *)&g, sizeof(g))) { free(p); close(a); close(b); continue; }
        *p = (struct pair){a, b};
        if (pthread_create(&t, NULL, relay, p)) { free(p); close(a); close(b); } else pthread_detach(t);
    }
    return NULL;
}
static void adb_listen(int port) {
    g_adb_port = port;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    pthread_t t;
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 8) || pthread_create(&t, NULL, adb_thread, (void *)(intptr_t)s))
        fprintf(stderr, "droidbox-enter: adb port %d: %s\n", port, strerror(errno));
}

/* --- the guest's own view of the system -------------------------------------------------------------------- */

static void mount_or_die(const char *from, const char *to, const char *type, unsigned long flags, const char *o) {
    if (mount(from, to, type, flags, o)) die(to);
}

static void node(const char *path, mode_t mode, int major, int minor) {
    if (mknod(path, S_IFCHR | mode, makedev(major, minor)) && errno != EEXIST) die(path);
    chmod(path, mode);
}

static void remount(const char *path, unsigned long flags) {
    mount_or_die(NULL, path, NULL, MS_REMOUNT | MS_BIND | MS_NOSUID | MS_NODEV | MS_NOEXEC | flags, NULL);
}
/* Parts of a read-only tree that stay writable */
static void writable(const char *path) {
    mount_or_die(path, path, NULL, MS_BIND, NULL);
    remount(path, 0);
}
static void read_only(const char *path) {
    mount_or_die(path, path, NULL, MS_BIND, NULL);
    remount(path, MS_RDONLY);
}

/* Puts a file with TEXT over a file of the kernel's. */
static void cover(const char *path, const char *name, const char *text) {
    char p[64];
    if (access(path, F_OK)) return;
    snprintf(p, sizeof(p), "dev/.%s", name);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0 || write(fd, text, strlen(text)) < 0) die(p);
    close(fd);
    mount_or_die(p, path, NULL, MS_BIND, NULL);
}

/* Android's system modules (APEX) are mounted from files. Guest and host share the loop devices, whose driver
 * hands out free ones. Devices that appear later are added by the guest's ueventd. */
static void loop_devices(void) {
    mkdir("dev/block", 0755);
    node("dev/loop-control", 0600, 10, 237);
    DIR *d = opendir("/sys/block");
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        char p[300];
        int major, minor;
        if (strncmp(e->d_name, "loop", 4)) continue;
        snprintf(p, sizeof(p), "/sys/block/%s/dev", e->d_name);
        FILE *f = fopen(p, "re");
        if (!f) continue;
        if (fscanf(f, "%d:%d", &major, &minor) == 2) {
            snprintf(p, sizeof(p), "dev/block/%s", e->d_name);
            if (mknod(p, S_IFBLK | 0600, makedev(major, minor)) && errno != EEXIST) die(p);
        }
        fclose(f);
    }
    closedir(d);
}

/* init insists on writing these and reading them back: it gets copies of the host's. */
static void own_settings(void) {
    static const char *const names[] = {"kernel/kptr_restrict", "vm/mmap_rnd_bits", "vm/mmap_rnd_compat_bits",
                                        "kernel/unprivileged_bpf_disabled"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
        char p[64], v[64] = "", name[16];
        snprintf(p, sizeof(p), "proc/sys/%s", names[i]);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if (read(fd, v, sizeof(v) - 1) < 0) v[0] = 0;
        close(fd);
        snprintf(name, sizeof(name), "setting%zu", i);
        cover(p, name, v);
    }
}

/* The phone's Download folder is also the guest's. Both keep such files under the same user and group, media_rw. It is
 * mounted in the guest's view only: whoever deletes the guest's data from outside finds an empty folder there. */
static void share_downloads(void) {
    const char *from = getenv("DROIDBOX_DOWNLOADS"); /* another folder, or empty for none */
    if (!from) from = "/data/media/0/Download";
    if (!*from) return;
    static const char *const dirs[] = {"data/media", "data/media/0", "data/media/0/Download"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++)
        if (!mkdir(dirs[i], 0770) && (chown(dirs[i], 1023, 1023) || chmod(dirs[i], 02770))) die(dirs[i]);
    if (mount(from, dirs[2], NULL, MS_BIND, NULL) ||
        mount(NULL, dirs[2], NULL, MS_REMOUNT | MS_BIND | MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_NOATIME, NULL))
        fprintf(stderr, "droidbox-enter: Downloads are not shared: %s: %s\n", from, strerror(errno));
}

/* The phone reads its /sdcard through FUSE, whose cache trusts that nobody else changes the files behind it. After a
 * change in Downloads the phone therefore has to forget what it knows: remounting makes the kernel drop all of that
 * file system that is not in use, and changes nothing else. A process of its own does it, with its own mounts. */
#define FUSE_MAGIC 0x65735546
#define WATCHED (IN_CLOSE_WRITE | IN_MOVE | IN_DELETE | IN_CREATE | IN_ONLYDIR)
static char *g_watched[2048]; /* folders by watch number */

static void watch_folder(int in, const char *path) {
    int w = inotify_add_watch(in, path, WATCHED);
    if (w < 0) return;
    if (w >= (int)(sizeof(g_watched) / sizeof(*g_watched))) { inotify_rm_watch(in, w); return; }
    free(g_watched[w]);
    g_watched[w] = strdup(path);
    DIR *d = opendir(path);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        char p[1024];
        if (e->d_type != DT_DIR || !strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(p, sizeof(p), "%s/%s", path, e->d_name) < (int)sizeof(p)) watch_folder(in, p);
    }
    if (d) closedir(d);
}

static pid_t refresh_phone(int lock) {
    static const char *const views[] = {"/mnt/user/0/emulated", "/storage/emulated"}, *view = NULL;
    const char *from = getenv("DROIDBOX_DOWNLOADS");
    if (!from) from = "/data/media/0/Download";
    struct statfs f;
    for (size_t i = 0; !view && i < sizeof(views) / sizeof(*views); i++)
        if (!statfs(views[i], &f) && (unsigned)f.f_type == FUSE_MAGIC) view = views[i];
    if (!*from || !view) return 0; /* before Android 11 it is no FUSE, and needs none of this */
    pid_t parent = getpid(), p = fork();
    if (p) return p;
    close(lock);
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent) _exit(0);
    int in = inotify_init1(IN_CLOEXEC);
    static const char own[] = "/mnt";
    if (in < 0 || unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) ||
        mount(view, own, NULL, MS_BIND, NULL)) {
        fprintf(stderr, "droidbox-enter: the phone may show old contents of Downloads: %s\n", strerror(errno));
        _exit(1);
    }
    watch_folder(in, from);
    static char b[65536] __attribute__((aligned(8)));
    for (ssize_t n; (n = read(in, b, sizeof(b))) > 0 || errno == EINTR; ) {
        for (char *q = b; n > 0 && q < b + n; ) {
            struct inotify_event *e = (void *)q;
            q += sizeof(*e) + e->len;
            if (e->mask & IN_Q_OVERFLOW) watch_folder(in, from);
            if (e->wd < 0 || e->wd >= (int)(sizeof(g_watched) / sizeof(*g_watched)) || !g_watched[e->wd]) continue;
            char c[1024];
            if ((e->mask & IN_ISDIR) && (e->mask & (IN_CREATE | IN_MOVED_TO)) &&
                snprintf(c, sizeof(c), "%s/%s", g_watched[e->wd], e->name) < (int)sizeof(c)) watch_folder(in, c);
            if (e->mask & IN_IGNORED) { free(g_watched[e->wd]); g_watched[e->wd] = NULL; }
        }
        if (mount(NULL, own, NULL, MS_REMOUNT | MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_NOATIME | MS_LAZYTIME, NULL))
            fprintf(stderr, "droidbox-enter: the phone may show old contents of Downloads: %s\n", strerror(errno));
        usleep(200000); /* many changes at once need this only once */
    }
    _exit(1);
}

/* Mounts the guest's root, on a loop device that goes away with the mount. */
static const char *mount_image(const char *image) {
    static char dir[] = "/mnt/droidbox-root", dev[64];
    int img = open(image, O_RDONLY | O_CLOEXEC), ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC), loop = -1;
    if (img < 0) die(image);
#define LABEL "u:object_r:apex_data_file:s0"
    for (int i = 0; i < 20 && loop < 0; i++) { /* somebody else may take the free one first */
        int n = ioctl(ctl, LOOP_CTL_GET_FREE);
        if (n < 0) die("loop device");
        snprintf(dev, sizeof(dev), "/dev/block/loop%d", n);
        for (int k = 0; k < 100 && (loop = open(dev, O_RDONLY | O_CLOEXEC)) < 0; k++) usleep(10000);
        if (loop < 0) die(dev);
        struct loop_config c = {.fd = img, .block_size = 4096,
                                .info = {.lo_flags = LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR | LO_FLAGS_DIRECT_IO}};
        if (ioctl(loop, LOOP_CONFIGURE, &c)) {
            close(loop);
            loop = -1;
        }
    }
    struct loop_info64 info;
    if (loop < 0 || ioctl(loop, LOOP_GET_STATUS64, &info)) die("loop device");
    /* Direct reads are not cached twice, and SELinux does not look at them. For others the file has to be marked like
     * those of Android's own modules, and then neither the app nor clearing its data can delete it. */
    if (!(info.lo_flags & LO_FLAGS_DIRECT_IO) && ioctl(loop, LOOP_SET_DIRECT_IO, 1ul)) {
        fprintf(stderr, "droidbox-enter: %s cannot be read directly: %s\n", image, strerror(errno));
        fsetxattr(img, "security.selinux", LABEL, sizeof(LABEL), 0);
    }
    mount_or_die("tmpfs", "/mnt", "tmpfs", 0, NULL); /* only seen here; the phone's /mnt is as before */
    mkdir(dir, 0755);
    mount_or_die(dev, dir, "erofs", MS_RDONLY | MS_NOATIME, "fscontext=u:object_r:labeledfs:s0,context=" LABEL); /* the guest's modules too */
    close(loop);
    close(img);
    close(ctl);
    return dir;
}

/* --- the phone's graphics driver ------------------------------------------------------------ */

static int read_file(const char *p, char *out, size_t size) {
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, out, size - 1);
    if (fd >= 0) close(fd);
    out[n > 0 ? n : 0] = 0;
    return n > 0;
}

static void copy_file(const char *from, const char *to, mode_t mode) {
    char buf[65536];
    int in = open(from, O_RDONLY | O_CLOEXEC), out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (in < 0 || out < 0) die(from);
    for (ssize_t n; (n = read(in, buf, sizeof(buf))); )
        if (n < 0 || write(out, buf, n) != n) die(to);
    close(in);
    close(out);
}

/* The name after "@5.0/" of the phone's buffer mapper, from the lists of what its vendor supplies. */
static int find_mapper(char *name, size_t size) {
    static const char *dirs[] = {"/vendor/etc/vintf/manifest", "/vendor/etc/vintf", "/odm/etc/vintf/manifest", "/odm/etc/vintf"};
    static char text[1 << 18];
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
        DIR *d = opendir(dirs[i]);
        for (struct dirent *e; d && (e = readdir(d)); ) {
            char p[512];
            if (!strstr(e->d_name, ".xml")) continue;
            snprintf(p, sizeof(p), "%s/%s", dirs[i], e->d_name);
            char *at = read_file(p, text, sizeof(text)) ? strstr(text, "<name>mapper</name>") : NULL;
            if (at) at = strstr(at, "@5.0/");
            if (!at) continue;
            size_t n = strcspn(at + 5, "<");
            snprintf(name, size, "%.*s", (int)n, at + 5);
            closedir(d);
            return 1;
        }
        if (d) closedir(d);
    }
    return 0;
}

/* The phone's service that allocates graphics buffers: its init script and program go to the guest. */
static int copy_allocator(const char *to) {
    static char text[65536];
    DIR *d = opendir("/vendor/etc/init");
    int found = 0;
    for (struct dirent *e; d && !found && (e = readdir(d)); ) {
        char p[512], program[256];
        snprintf(p, sizeof(p), "/vendor/etc/init/%s", e->d_name);
        if (!strstr(e->d_name, ".rc") || !strstr(e->d_name, "allocator") || !read_file(p, text, sizeof(text)) ||
            sscanf(text, "service %*s %255s", program) != 1 || strncmp(program, "/vendor/bin/hw/", 15))
            continue;
        char q[1024];
        snprintf(q, sizeof(q), "%s/etc/init/%s", to, e->d_name);
        copy_file(p, q, 0644);
        snprintf(q, sizeof(q), "%s/bin/hw/%s", to, program + 15);
        copy_file(program, q, 0755);
        found = 1;
    }
    if (d) closedir(d);
    return found;
}

static void device_nodes(const char *dir) { /* the graphics driver's, with the phone's numbers, rights and labels */
    static const char *names[] = {"kgsl-3d0", "mali", "pvr", "dri", "dma_heap", "ion", "goldfish_", "genlock", "xclipse", "sw_sync",
                                  "ashmem" /* shared memory of the libraries that come with it */};
    char p[512], q[512];
    snprintf(p, sizeof(p), "/dev/%s", dir);
    DIR *d = opendir(p);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        struct stat st;
        int wanted = *dir != 0;
        for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) wanted |= !strncmp(e->d_name, names[i], strlen(names[i]));
        snprintf(p, sizeof(p), "/dev/%s%s%s", dir, *dir ? "/" : "", e->d_name);
        if (e->d_name[0] == '.' || !wanted || lstat(p, &st)) continue;
        snprintf(q, sizeof(q), "%s", p + 1);
        if (S_ISDIR(st.st_mode) && !*dir) {
            mkdir(q, 0755);
            device_nodes(e->d_name);
        } else if (S_ISCHR(st.st_mode)) {
            if (mknod(q, st.st_mode, st.st_rdev) || chown(q, st.st_uid, st.st_gid)) die(q);
            /* A buffer of the driver may hold the open device, and the app may take that only with the phone's label. */
            char label[256];
            ssize_t n = getxattr(p, "security.selinux", label, sizeof(label));
            if (n > 0) setxattr(q, "security.selinux", label, n, 0);
        }
    }
    if (d) closedir(d);
}

/* Lets the guest use the phone's own driver: nothing translates between an app and the GPU, and the phone can show
 * the guest's buffers as they are. Needs a phone whose vendor part has the mapper of Android 15 or later. */
static void phone_graphics(const char *root) {
    char name[128], o[2048];
    if (!find_mapper(name, sizeof(name))) {
        fprintf(stderr, "droidbox-enter: this phone's graphics buffers are of an older kind\n");
        exit(1);
    }
    static const char *dirs[] = {"dev/.vendor", "dev/.vendor/bin", "dev/.vendor/bin/hw", "dev/.vendor/etc",
                                 "dev/.vendor/etc/init", "dev/.vendor/etc/vintf", "dev/.vendor/etc/vintf/manifest"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) mkdir(dirs[i], 0755);
    if (!copy_allocator("dev/.vendor")) die("the phone's graphics allocator");
    int fd = open("dev/.vendor/etc/init/android.hardware.graphics.allocator@2.0-service.rc", O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd); /* the guest's own is not started */
    FILE *f = fopen("dev/.vendor/etc/vintf/manifest/droidbox-graphics.xml", "we");
    if (!f) die("manifest");
    fprintf(f, "<manifest version=\"1.0\" type=\"device\">\n"
               "<hal format=\"aidl\"><name>android.hardware.graphics.allocator</name><version>2</version>"
               "<fqname>IAllocator/default</fqname></hal>\n"
               "<hal format=\"native\"><name>mapper</name><fqname>@5.0/%s</fqname></hal>\n</manifest>\n", name);
    fclose(f);
    snprintf(o, sizeof(o), "lowerdir=%s/dev/.vendor:%s/vendor", root, root);
    mount_or_die("overlay", "vendor", "overlay", MS_RDONLY, o);
    snprintf(o, sizeof(o), "lowerdir=/vendor/lib64:%s/vendor/lib64", root); /* the driver's own libraries first */
    mount_or_die("overlay", "vendor/lib64", "overlay", MS_RDONLY, o);
    device_nodes("");
}

static void enter_root(const char *root, const char *data, const char *run_dir, const char *cmdline) {
    mount_or_die(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
    char filesystems[4096];
    int fd = open("/proc/filesystems", O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? 0 : read(fd, filesystems, sizeof(filesystems) - 1);
    if (fd >= 0) close(fd);
    filesystems[n > 0 ? n : 0] = 0;
    /* The host's SELinux policy knows nothing of the guest, whose libraries look here for whether there is one. */
    char *s = strstr(filesystems, "nodev\tselinuxfs\n");
    if (s) memmove(s, s + 16, strlen(s + 16) + 1);

    root = mount_image(root);
    if (chdir(root)) die(root);
    /* The rest of the root is read-only; these are written to, and kept next to the data. */
    static const char *const kept[] = {"metadata", "cache"};
    for (size_t i = 0; i < sizeof(kept) / sizeof(*kept); i++) {
        char p[512];
        snprintf(p, sizeof(p), "%s-%s", data, kept[i]);
        mkdir(p, 0771);
        mount_or_die(p, kept[i], NULL, MS_BIND, NULL);
        mount_or_die(NULL, kept[i], NULL, MS_REMOUNT | MS_BIND | MS_NOSUID | MS_NODEV, NULL);
    }
    mount_or_die("tmpfs", "ipc", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0777");
    mount_or_die(data, "data", NULL, MS_BIND, NULL);
    mount_or_die(NULL, "data", NULL, MS_REMOUNT | MS_BIND | MS_NOATIME | MS_NOSUID | MS_NODEV, NULL);
    share_downloads();
    mount_or_die("tmpfs", "dev", "tmpfs", MS_NOSUID, "mode=755,size=64m");
    mkdir("dev/pts", 0755);
    mkdir("dev/droidbox", 0755);
    mount_or_die(run_dir, "dev/droidbox", NULL, MS_BIND, NULL);
    mount_or_die("devpts", "dev/pts", "devpts", MS_NOSUID | MS_NOEXEC, "newinstance,ptmxmode=0666,mode=0620,gid=5");
    node("dev/null", 0666, 1, 3);
    node("dev/zero", 0666, 1, 5);
    node("dev/full", 0666, 1, 7);
    node("dev/random", 0666, 1, 8);
    node("dev/urandom", 0666, 1, 9);
    node("dev/kmsg", 0600, 1, 11);
    node("dev/tty", 0666, 5, 0);
    node("dev/fuse", 0660, 10, 229);
    mkdir("dev/net", 0755);
    node("dev/net/tun", 0660, 10, 200);
    if (symlink("pts/ptmx", "dev/ptmx")) die("dev/ptmx");
    node("dev/console", 0600, 1, 3);
    loop_devices();
    if (strstr(cmdline, "redroid_gpu_mode=phone")) phone_graphics(root);

    /* From here on: what init's first stage does. It is left out, because it would mount a /proc without the covers. */
    mkdir("dev/socket", 0755);
    mkdir("dev/dm-user", 0755);
    mount_or_die("tmpfs", "mnt", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755,uid=0,gid=1000");
    mkdir("mnt/vendor", 0755);
    mkdir("mnt/product", 0755);
    mount_or_die("tmpfs", "debug_ramdisk", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755,uid=0,gid=0");
    mount_or_die("tmpfs", "second_stage_resources", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755,uid=0,gid=0");
    mount_or_die("proc", "proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, "hidepid=2,gid=3009");
    mount_or_die("sysfs", "sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    read_only("sys");
    writable("sys/devices/virtual/block"); /* read-ahead of the loop devices */
    writable("sys/fs"); /* where init mounts cgroups and bpf */
    read_only("proc/sys");
    writable("proc/sys/net"); /* of the guest's own network */
    own_settings();
    cover("proc/sysrq-trigger", "sysrq", "");
    cover("proc/cmdline", "cmdline", cmdline);
    cover("proc/bootconfig", "bootconfig", "");
    cover("proc/filesystems", "filesystems", filesystems);
    mount_or_die("tmpfs", "tmp", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777");

    if (syscall(SYS_pivot_root, ".", ".") || umount2(".", MNT_DETACH) || chdir("/")) die("pivot_root");
}

static void drop_capabilities(void) {
    /* Restarting the machine, its kernel modules and its clock are the host's. */
    static const int drop[] = {CAP_SYS_BOOT, CAP_SYS_MODULE, CAP_SYS_TIME};
    for (size_t i = 0; i < sizeof(drop) / sizeof(*drop); i++)
        if (prctl(PR_CAPBSET_DROP, drop[i], 0, 0, 0)) die("capabilities");
}

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { if (s != SIGCHLD) g_stop = 1; }

/* The app asks for the end with a file `stop`. It is also the end when the app or its data is removed. */
static int unwanted(const char *run_dir, int image) {
    struct stat s;
    char p[512];
    snprintf(p, sizeof(p), "%s/stop", run_dir);
    return !access(p, F_OK) || access(run_dir, F_OK) || (!fstat(image, &s) && !s.st_nlink);
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: droidbox-enter ROOT_IMAGE DATA RUN_DIR [androidboot.NAME=VALUE...]\n");
        return 2;
    }
    /* Whatever the caller left open (adb's shell leaves a socket) would reach every process of the guest, and its
     * zygote aborts on a socket it does not know. */
    for (long fd = sysconf(_SC_OPEN_MAX); --fd > 2;) close((int)fd);
    signal(SIGPIPE, SIG_IGN);
    const char *port = getenv("DROIDBOX_ADB_PORT");
    /* Locked as long as the guest runs: the app looks at this. */
    char alive[512];
    snprintf(alive, sizeof(alive), "%s/alive", argv[3]);
    int lock = open(alive, O_RDWR | O_CREAT | O_CLOEXEC, 0666), image = open(argv[1], O_RDONLY | O_CLOEXEC);
    if (lock < 0) die(alive);
    if (image < 0) die(argv[1]);
    fchmod(lock, 0666);
    if (flock(lock, LOCK_EX | LOCK_NB)) {
        fprintf(stderr, "droidbox-enter: Android is running already\n");
        return 3;
    }
    end_guest(); /* what an earlier start may have left */
    network_down();

    int go[2], ready[2];
    if (pipe2(go, O_CLOEXEC) || pipe2(ready, O_CLOEXEC)) die("pipe");
    pid_t guest = fork();
    if (guest < 0) die("fork");
    if (!guest) {
        char c = 0;
        setsid();
        join_cgroups();
        if (unshare(CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWUTS | CLONE_NEWCGROUP)) die("unshare");
        if (write(ready[1], &c, 1) != 1 || read(go[0], &c, 1) != 1) _exit(1);
        run("ip link set lo up; ip addr add " NET ".2/24 dev eth0; ip link set eth0 up; ip route add default via " NET ".1");
        sethostname(NAME, strlen(NAME));
        char cmdline[4096];
        size_t n = snprintf(cmdline, sizeof(cmdline), "qemu=1 androidboot.hardware=redroid");
        for (int i = 4; i < argc && n < sizeof(cmdline); i++)
            n += snprintf(cmdline + n, sizeof(cmdline) - n, " %s", argv[i]);
        /* What the phone's driver goes by; gpu_config.sh sets the first two. */
        static const char *const props[][2] = {
            {"ro.hardware.egl", "phone_egl"}, {"ro.hardware.vulkan", "phone_vulkan"},
            {"ro.boot.hardware.gltransport", "hardware.gltransport"},
            {"ro.boot.qemu.gltransport.name", "qemu.gltransport.name"},
            {"ro.boot.qemu.gltransport.drawFlushInterval", "qemu.gltransport.drawFlushInterval"}};
        for (size_t i = 0; i < sizeof(props) / sizeof(*props) && n < sizeof(cmdline); i++) {
            char v[PROP_VALUE_MAX];
            if (__system_property_get(props[i][0], v) > 0)
                n += snprintf(cmdline + n, sizeof(cmdline) - n, " androidboot.%s=%s", props[i][1], v);
        }
        umask(0);
        enter_root(argv[1], argv[2], argv[3], cmdline);
        umask(022);
        drop_capabilities();
        prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0); /* what being process 1 does otherwise */
        int null = open("/dev/null", O_RDWR | O_CLOEXEC);
        for (int i = 0; i < 3; i++) dup2(null, i);
        char *a[256] = {"/init", "second_stage"}; /* redroid's init reads androidboot.* here */
        int k = 2;
        for (char *w = strtok(cmdline, " "); w && k < 255; w = strtok(NULL, " ")) a[k++] = w;
        char *env[] = {"PATH=/product/bin:/system/bin:/vendor/bin", NULL};
        execve("/init", a, env);
        _exit(127);
    }
    char c = 0;
    close(ready[1]);
    if (read(ready[0], &c, 1) != 1) { end_guest(); return 1; }
    network_up(guest);
    adb_listen(port ? atoi(port) : 5565);
    struct sigaction sa = {.sa_handler = on_signal};
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL); /* ends the sleep below */
    if (write(go[1], &c, 1) != 1) die("start");
    pid_t refresher = refresh_phone(lock);
    int status = 0;
    while (!g_stop && waitpid(guest, &status, WNOHANG) != guest)
        if (unwanted(argv[3], image)) g_stop = 1;
        else sleep(1);
    if (!g_stop)
        fprintf(stderr, "droidbox-enter: Android ended (%s %d)\n", WIFSIGNALED(status) ? "signal" : "status",
                WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    if (refresher > 0) kill(refresher, SIGKILL);
    end_guest();
    network_down();
    return g_stop ? 0 : 1;
}
