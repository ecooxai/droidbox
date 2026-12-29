package com.droidbox.app;

import android.view.Surface;

/** android/app/native/window.c */
final class Native {
    static { System.loadLibrary("droidbox"); }

    static final int RUNS = 1, SHOWN = 2;

    static native void start(String dir);
    static native void surface(Surface s, int width, int height);
    static native void touch(int action, int id, float x, float y, boolean more);
    static native void key(int action, int code, int scan, int meta, int repeat);
    static native int state();
    static native int turn();

    static volatile Runnable onTurned;
    /** From a thread of the native side */
    static void turned() {
        Runnable r = onTurned;
        if (r != null) r.run();
    }
}
