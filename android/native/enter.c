/* droidbox-enter: runs the guest Android on the kernel of the Android phone it is on. Needs root.
 *
 * usage: droidbox-enter ROOTFS DATA RUN_DIR [androidboot.NAME=VALUE...]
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
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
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
static void *adb_thread(void *arg) {
    int s = (int)(intptr_t)arg;
    for (;;) {
        int a = accept4(s, NULL, NULL, SOCK_CLOEXEC);
        if (a < 0) { usleep(100000); continue; }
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

static void enter_root(const char *root, const char *data, const char *run_dir, const char *cmdline) {
    mount_or_die(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
    mount_or_die(root, root, NULL, MS_BIND, NULL);
    /* the host mounts /data with nodev, and nosuid would break su */
    mount_or_die(NULL, root, NULL, MS_REMOUNT | MS_BIND | MS_NOATIME, NULL);
    char filesystems[4096];
    int fd = open("/proc/filesystems", O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? 0 : read(fd, filesystems, sizeof(filesystems) - 1);
    if (fd >= 0) close(fd);
    filesystems[n > 0 ? n : 0] = 0;
    /* The host's SELinux policy knows nothing of the guest, whose libraries look here for whether there is one. */
    char *s = strstr(filesystems, "nodev\tselinuxfs\n");
    if (s) memmove(s, s + 16, strlen(s + 16) + 1);

    if (chdir(root)) die(root);
    mount_or_die(data, "data", NULL, MS_BIND, NULL);
    mount_or_die(NULL, "data", NULL, MS_REMOUNT | MS_BIND | MS_NOATIME | MS_NOSUID | MS_NODEV, NULL);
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
static void on_signal(int s) { (void)s; g_stop = 1; }

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: droidbox-enter ROOTFS DATA RUN_DIR [androidboot.NAME=VALUE...]\n");
        return 2;
    }
    /* Whatever the caller left open (adb's shell leaves a socket) would reach every process of the guest, and its
     * zygote aborts on a socket it does not know. */
    for (long fd = sysconf(_SC_OPEN_MAX); --fd > 2;) close((int)fd);
    signal(SIGPIPE, SIG_IGN);
    const char *port = getenv("DROIDBOX_ADB_PORT");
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
        umask(0);
        enter_root(argv[1], argv[2], argv[3], cmdline);
        umask(022);
        drop_capabilities();
        prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0); /* what being process 1 does otherwise */
        int null = open("/dev/null", O_RDWR | O_CLOEXEC);
        for (int i = 0; i < 3; i++) dup2(null, i);
        char **a = calloc(argc + 4, sizeof(*a));
        int k = 0;
        a[k++] = "/init";
        a[k++] = "second_stage";
        a[k++] = "qemu=1";
        a[k++] = "androidboot.hardware=redroid";
        for (int i = 4; i < argc; i++) a[k++] = argv[i];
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
    if (write(go[1], &c, 1) != 1) die("start");
    int status = 0;
    while (!g_stop && waitpid(guest, &status, 0) != guest) {}
    if (!g_stop)
        fprintf(stderr, "droidbox-enter: Android ended (%s %d)\n", WIFSIGNALED(status) ? "signal" : "status",
                WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    end_guest();
    network_down();
    return g_stop ? 0 : 1;
}
