package com.droidbox.app;

import android.Manifest;
import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.net.ConnectivityManager;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.os.Build;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.EOFException;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.nio.file.Files;
import java.util.zip.GZIPInputStream;

/** The guest of the app that needs no root: Android 11, whose programs are processes of this app, run by the engine
 *  (rootless/engine.c). This class takes the place of the one of the app for phones with root. */
final class Guest {
    interface Progress { void at(int percent); }

    final boolean asksRoot = false;

    final File files, root, run, script, log;
    private final Context context;
    private final String engine, renderer, buffers;
    private static boolean serving;

    Guest(Context c) {
        context = c;
        File f = c.getFilesDir();
        try {
            f = f.getCanonicalFile(); // the engine compares paths with what the kernel calls them
        } catch (IOException e) {
            // Then it is what it is.
        }
        files = f;
        root = new File(files, "r"); // short, since the names of sockets in it may have 107 letters
        run = new File(root, "dev/droidbox");
        script = new File(files, "start.sh");
        log = new File(files, "log.txt");
        String programs = c.getApplicationInfo().nativeLibraryDir;
        engine = programs + "/libdroidbox-engine.so";
        renderer = programs + "/libdroidbox-venus.so";
        buffers = programs + "/libdroidbox-gpu.so";
    }

    synchronized void serve() {
        if (serving) return;
        serving = true;
        run.mkdirs();
        Native.start(run.getPath());
        showNetwork();
    }

    /** Tells the guest how the phone is connected; see rootless/guest/services. */
    private void showNetwork() {
        ConnectivityManager m = context.getApplicationContext().getSystemService(ConnectivityManager.class);
        write("");
        m.registerDefaultNetworkCallback(new ConnectivityManager.NetworkCallback() {
            private LinkProperties link;
            private boolean unmetered;
            private String told = "";

            @Override public void onLinkPropertiesChanged(Network n, LinkProperties p) { link = p; tell(); }
            @Override public void onCapabilitiesChanged(Network n, NetworkCapabilities c) {
                unmetered = c.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED);
                tell();
            }
            @Override public void onLost(Network n) { link = null; tell(); }

            private void tell() {
                StringBuilder s = new StringBuilder();
                if (link != null && link.getInterfaceName() != null) {
                    s.append("interface ").append(link.getInterfaceName()).append('\n');
                    for (LinkAddress a : link.getLinkAddresses()) s.append("address ").append(a).append('\n');
                    for (InetAddress a : link.getDnsServers()) s.append("dns ").append(a.getHostAddress()).append('\n');
                    if (unmetered) s.append("unmetered\n");
                }
                if (!s.toString().equals(told)) write(told = s.toString());
            }
        });
    }

    private void write(String network) {
        try {
            Files.write(new File(run, "network").toPath(), network.getBytes());
        } catch (IOException e) {
            Log.w("droidbox", "the guest does not learn of the network", e);
        }
    }

    String refusal() { return "Android did not start.\n"; }

    /** The phone's Downloads are also the guest's, if the user allows it. The engine follows this link. */
    private void showDownloads() {
        File link = new File(run, "downloads");
        link.delete();
        if (context.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) != android.content.pm.PackageManager.PERMISSION_GRANTED) return;
        File d = android.os.Environment.getExternalStoragePublicDirectory(android.os.Environment.DIRECTORY_DOWNLOADS);
        d.mkdirs();
        try {
            Os.symlink(d.getCanonicalPath(), link.getPath());
        } catch (IOException | ErrnoException e) {
            Log.w("droidbox", "the guest has its own Downloads", e);
        }
    }

    /** What the switch in the developer options sets; the other name is for a computer. */
    private static String property(String name) {
        try (InputStream in = new ProcessBuilder("getprop", name).start().getInputStream()) {
            return new String(in.readAllBytes()).trim();
        } catch (IOException e) {
            return "";
        }
    }

    static final String[] PERMISSIONS = {Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO,
            Manifest.permission.WRITE_EXTERNAL_STORAGE, Manifest.permission.READ_EXTERNAL_STORAGE};

    /** Android 12 and later end an app's processes when all apps together have more than 32. */
    boolean limited() {
        String name = "settings_enable_monitor_phantom_procs", set = Settings.Global.getString(context.getContentResolver(), name);
        if (set == null || set.isEmpty()) set = property("persist.sys.fflag.override." + name);
        return Build.VERSION.SDK_INT >= 31 && !"false".equals(set);
    }

    /** Names the Android in the APK; an APK for development has none and uses what an earlier one unpacked. */
    private String version() throws IOException {
        try (InputStream in = context.getAssets().open("root.id")) {
            return new String(in.readAllBytes());
        } catch (java.io.FileNotFoundException e) {
            return null;
        }
    }

    /** Unpacks Android out of the APK, after installing and after an update that has another one; what the guest has stored stays. */
    void install(Progress progress) throws IOException {
        File mark = new File(files, "version"), fresh = new File(files, "n");
        String now = version();
        if (now == null && root.exists()) return;
        if (now == null) throw new IOException("this APK has no Android inside");
        if (mark.exists() && now.equals(new String(Files.readAllBytes(mark.toPath())))) return;
        mark.delete();
        kill();
        delete(fresh);
        try (AssetFileDescriptor a = context.getAssets().openFd("root.tgz")) {
            long size = a.getLength();
            if (files.getUsableSpace() < 4 * size) throw new IOException("Android needs " + ((4 * size >> 30) + 1) + " GB of free storage");
            Counted in = new Counted(a.createInputStream());
            unpack(new GZIPInputStream(in, 1 << 16), fresh, () -> progress.at((int) (100 * in.count / size)));
        } catch (ErrnoException e) {
            throw new IOException(e);
        }
        new File(fresh, "dev").mkdirs();
        delete(new File(fresh, "dev/droidbox"));
        move(run, new File(fresh, "dev/droidbox"));
        File data = new File(root, "data");
        if (data.exists()) {
            delete(new File(fresh, "data"));
            move(data, new File(fresh, "data"));
        }
        delete(root);
        move(fresh, root);
        Files.write(mark.toPath(), now.getBytes());
    }

    private static void move(File from, File to) throws IOException {
        if (!from.renameTo(to)) throw new IOException(from + " cannot be moved");
    }

    private static void delete(File f) throws IOException {
        File[] in = Files.isSymbolicLink(f.toPath()) ? null : f.listFiles();
        if (in != null) for (File x : in) delete(x);
        Files.deleteIfExists(f.toPath());
    }

    private static final class Counted extends FilterInputStream {
        volatile long count;
        Counted(InputStream in) { super(in); }
        @Override public int read(byte[] b, int off, int n) throws IOException {
            int r = super.read(b, off, n);
            if (r > 0) count += r;
            return r;
        }
        @Override public int read() throws IOException {
            int r = super.read();
            if (r >= 0) count++;
            return r;
        }
    }

    private static void fill(InputStream in, byte[] b, int n) throws IOException {
        for (int got = 0, r; got < n; got += r) if ((r = in.read(b, got, n - got)) < 0) throw new EOFException("the app's file is damaged");
    }

    private static String text(byte[] b, int at, int most) {
        int n = 0;
        while (n < most && b[at + n] != 0) n++;
        return new String(b, at, n);
    }

    /** A tar file as GNU tar writes it, with folders, files and symbolic links. */
    private static void unpack(InputStream in, File to, Runnable step) throws IOException, ErrnoException {
        byte[] head = new byte[512], b = new byte[1 << 18];
        String longName = null, longLink = null;
        to.mkdirs();
        for (int files = 0; ; files++) {
            fill(in, head, 512);
            if (head[0] == 0) return;
            String name = text(head, 0, 100), link = text(head, 157, 100);
            int mode = Integer.parseInt(text(head, 100, 8).trim(), 8);
            long size = Long.parseLong(text(head, 124, 12).trim(), 8), padding = -size & 511;
            char type = (char) head[156];
            if (type == 'L' || type == 'K') {
                byte[] s = new byte[(int) (size + padding)];
                fill(in, s, s.length);
                if (type == 'L') longName = text(s, 0, s.length); else longLink = text(s, 0, s.length);
                continue;
            }
            if (longName != null) name = longName;
            if (longLink != null) link = longLink;
            longName = longLink = null;
            if (("/" + name + "/").contains("/../")) throw new IOException(name);
            String path = to + "/" + name;
            if (type == '5') {
                new File(path).mkdirs();
            } else if (type == '2') {
                Os.symlink(link, path);
            } else if (type == '0') {
                FileDescriptor f = Os.open(path, OsConstants.O_WRONLY | OsConstants.O_CREAT | OsConstants.O_EXCL, (mode & 0755) | 0600);
                try {
                    for (long left = size; left > 0; ) {
                        int n = (int) Math.min(left, b.length);
                        fill(in, b, n);
                        for (int done = 0; done < n; ) done += Os.write(f, b, done, n - done);
                        left -= n;
                    }
                } finally {
                    Os.close(f);
                }
                fill(in, b, (int) padding);
            } else {
                throw new IOException(name + ": type " + type);
            }
            if ((files & 15) == 0) step.run();
        }
    }

    private static String screen(int width, int height, int dpi, double k) {
        return "androidboot.redroid_width=" + Math.round(width * k / 2) * 2 + " androidboot.redroid_height=" + Math.round(height * k / 2) * 2
                + " androidboot.redroid_dpi=" + Math.round(dpi * k);
    }

    void writeScript(int width, int height, int dpi, int fps) throws IOException {
        // Without a usable GPU the guest draws on the processor: 720 lines are enough for that
        double k = Math.min(1, 720.0 / Math.min(width, height));
        String kill = "for p in /proc/[0-9]*; do case $(readlink $p/exe 2>/dev/null) in " + engine + "|" + renderer + "|" + buffers
                + ") kill -9 ${p#/proc/} ;; esac; done\n";
        Files.write(new File(files, "stop.sh").toPath(), kill.getBytes());
        Files.write(script.toPath(), ("cd " + root + " || exit 1\n"
                + "exec 9> dev/droidbox/alive\n"
                + "flock -n 9 9<&9 || exit 0\n"
                + kill
                + "rm -rf dev/__properties__ dev/socket\n"
                + "mkdir -p dev/socket\n"
                + ": > dev/kmsg\n"
                + "rm -f dev/droidbox/gpu.sock dev/droidbox/venus.sock\n"
                + "screen='" + screen(width, height, dpi, k) + " androidboot.redroid_gpu_mode=guest'\n"
                + "if [ ! -e ../no-gpu ] && " + buffers + " --check 9>&-; then\n"
                + "  " + buffers + " dev/droidbox 9>&- &\n"
                + "  DROIDBOX_GPU_SOCKET=dev/droidbox/gpu.sock " + renderer + " --venus --no-virgl --socket-path dev/droidbox/venus.sock 9>&- &\n"
                + "  for i in 1 2 3 4 5 6 7 8 9 10; do\n"
                + "    [ -S dev/droidbox/gpu.sock -a -S dev/droidbox/venus.sock ] && break\n"
                + "    sleep 0.1\n"
                + "  done\n"
                + "  screen='" + screen(width, height, dpi, 1) + " androidboot.redroid_gpu_mode=host androidboot.droidbox_ahb=1'\n"
                + "fi\n"
                + "env -i PATH=/system/bin:/vendor/bin SELINUX_STARTED_AT=1 /system/bin/sh -c 'exec \"$0\" \"$@\"' " /* the path has a =, which env would take */ + engine + " 0 " + root
                + " /system/bin/init init second_stage androidboot.hardware=redroid"
                + " androidboot.droidbox_fps=" + Math.min(fps, 60) + " $screen 9>&-\n"
                + "echo \"init ended: $?\"\n"
                + kill).getBytes());
    }

    boolean start() {
        showDownloads();
        try {
            new ProcessBuilder("sh", script.getPath()).redirectErrorStream(true).redirectOutput(log).start().getOutputStream().close();
            for (int i = 0; i < 20 && Native.state() == 0; i++) Thread.sleep(100);
        } catch (IOException e) {
            return false;
        } catch (InterruptedException e) {
            return false;
        }
        return Native.state() != 0;
    }

    private void kill() {
        try {
            File stop = new File(files, "stop.sh");
            if (stop.exists()) new ProcessBuilder("sh", stop.getPath()).start().waitFor();
        } catch (IOException e) {
            // Nothing to end, then.
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    void stop() { new Thread(this::kill).start(); }
}
