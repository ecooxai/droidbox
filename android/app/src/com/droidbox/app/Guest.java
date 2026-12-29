package com.droidbox.app;

import android.Manifest;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.res.AssetFileDescriptor;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.file.Files;

/** The guest's files, and its start and end. Everything is in the app's own folder, so that clearing or removing the
 *  app also clears or removes the guest. */
final class Guest {
    interface Progress { void at(int percent); }

    final boolean asksRoot = true;

    final File files, run, image, script, log;
    private final Context context;
    private static boolean serving;

    Guest(Context c) {
        context = c;
        files = c.getFilesDir();
        run = new File(files, "run");
        image = new File(files, "root.img");
        script = new File(files, "start.sh");
        log = new File(files, "log.txt");
    }

    /** Opens the sockets that the guest looks for. */
    synchronized void serve() {
        if (serving) return;
        serving = true;
        run.mkdirs();
        // The guest's services have uids of their own. Other apps cannot get here: the folder around it is private.
        run.setExecutable(true, false);
        run.setReadable(true, false);
        Native.start(run.getPath());
    }

    /** What to say when it did not start. */
    String refusal() {
        return "droidbox needs root to run Android, and this phone did not give it.\n\n"
                + "On a phone that is rooted, allow droidbox in the root manager and open it again.\n\n"
                + "With a computer, on an emulator or a phone with a debuggable system:\n\n"
                + "adb root\nadb shell sh " + script;
    }

    /** Whether Android may end the guest's processes for being too many: not those of root. */
    boolean limited() { return false; }

    static final String[] PERMISSIONS = {Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO, Manifest.permission.POST_NOTIFICATIONS};

    private String version() throws IOException {
        try {
            PackageInfo p = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            return p.getLongVersionCode() + " " + p.lastUpdateTime;
        } catch (Exception e) {
            throw new IOException(e);
        }
    }

    /** Copies Android out of the APK, after installing and after each update of the app. */
    void install(Progress progress) throws IOException {
        File mark = new File(files, "version");
        String now = version();
        if (image.exists() && mark.exists() && now.equals(new String(Files.readAllBytes(mark.toPath())))) return;
        mark.delete();
        File part = new File(files, "root.img.new");
        try (AssetFileDescriptor a = context.getAssets().openFd("root.img");
                FileInputStream in = a.createInputStream(); FileOutputStream out = new FileOutputStream(part)) {
            long size = a.getLength(), room = files.getUsableSpace() + part.length();
            if (room < size + (1L << 30)) throw new IOException("Android needs " + ((size >> 30) + 2) + " GB of free storage");
            FileChannel from = in.getChannel();
            for (long done = 0, start = a.getStartOffset(); done < size; ) {
                long n = from.transferTo(start + done, Math.min(16 << 20, size - done), out.getChannel());
                if (n <= 0) throw new IOException("the app's file is damaged");
                done += n;
                progress.at((int) (100 * done / size));
            }
            out.getFD().sync();
        }
        if (!part.renameTo(image)) throw new IOException("root.img");
        Files.write(mark.toPath(), now.getBytes());
    }

    /** What has to be run as root. */
    void writeScript(int width, int height, int dpi, int fps) throws IOException {
        String enter = context.getApplicationInfo().nativeLibraryDir + "/libdroidbox-enter.so";
        Files.write(script.toPath(), ("#!/system/bin/sh\n"
                + "# Starts droidbox's Android. Run as root.\n"
                + "[ \"$(id -u)\" = 0 ] || { echo 'this needs root' >&2; exit 1; }\n"
                + "cd " + files + " || exit 1\n"
                + "rm -f run/stop\n"
                + "mkdir -p data\n"
                + "setsid nohup " + enter + " " + files + "/root.img " + files + "/data " + run
                + " androidboot.redroid_width=" + width + " androidboot.redroid_height=" + height
                + " androidboot.redroid_dpi=" + dpi + " androidboot.droidbox_fps=" + fps
                + " androidboot.redroid_gpu_mode=phone androidboot.use_memfd=1"
                + " > log.txt 2>&1 < /dev/null &\n").getBytes());
    }

    /** Asks for root; false if this phone gives none. Blocks while the user is asked. */
    boolean start() {
        new File(run, "stop").delete();
        try {
            return new ProcessBuilder("su", "-c", "sh " + script).redirectErrorStream(true)
                    .redirectOutput(new File("/dev/null")).start().waitFor() == 0;
        } catch (IOException e) {
            return false;
        } catch (InterruptedException e) {
            return false;
        }
    }

    void stop() {
        try {
            new File(run, "stop").createNewFile();
        } catch (IOException e) {
            // Then it goes on, and the notification stays.
        }
    }
}
