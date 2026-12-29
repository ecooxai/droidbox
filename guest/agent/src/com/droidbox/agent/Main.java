package com.droidbox.agent;

import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Looper;
import android.os.SystemClock;
import android.view.InputEvent;
import android.view.KeyEvent;
import android.view.MotionEvent;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.lang.reflect.Method;

/** Puts what the window on the host receives into Android's input. Started by init with app_process. */
public final class Main {
    private static final String SOCKET = "/dev/droidbox/input.sock";
    private static final int TOUCH = 1, KEY = 2, SCROLL = 3;
    private static final int SOURCE_TOUCHSCREEN = 0x1002, SOURCE_MOUSE = 0x2002, SOURCE_KEYBOARD = 0x101;
    private static final int ACTION_DOWN = 0, ACTION_UP = 1, ACTION_MOVE = 2, ACTION_CANCEL = 3, ACTION_SCROLL = 8;
    private static final int AXIS_VSCROLL = 9, AXIS_HSCROLL = 10;
    private static final int VIRTUAL_KEYBOARD = -1;

    private static volatile DataOutputStream current; // the connection to the window
    private static Object inputManager;
    private static Method inject;
    private static long touchDown;
    private static final long[] keyDown = new long[512]; // when each key went down
    private static final int MAX_FINGERS = 10;
    private static int fingers;
    private static final int[] finger = new int[MAX_FINGERS]; // their ids
    private static final MotionEvent.PointerCoords[] place = new MotionEvent.PointerCoords[MAX_FINGERS];

    public static void main(String[] args) throws Exception {
        Looper.prepareMainLooper();
        Class<?> c;
        try {
            c = Class.forName("android.hardware.input.InputManagerGlobal");
        } catch (ClassNotFoundException e) { // before Android 14
            c = Class.forName("android.hardware.input.InputManager");
        }
        inputManager = c.getMethod("getInstance").invoke(null);
        inject = c.getMethod("injectInputEvent", InputEvent.class, int.class);
        while (true) {
            try (LocalSocket s = new LocalSocket()) {
                s.connect(new LocalSocketAddress(SOCKET, LocalSocketAddress.Namespace.FILESYSTEM));
                System.out.println("connected to the window");
                watchRotation(new DataOutputStream(s.getOutputStream()));
                DataInputStream in = new DataInputStream(s.getInputStream());
                while (true) handle(in.readInt(), in.readInt(), in.readInt(), in.readInt(), in.readInt(),
                        in.readInt(), in.readInt());
            } catch (IOException e) {
                if (fingers > 0) touch(ACTION_CANCEL, finger[0], (int) place[0].x, (int) place[0].y, false); // no finger stays down without a window
            }
            SystemClock.sleep(500);
        }
    }

    /** Tells the window how the screen is turned, until the connection ends. */
    private static void watchRotation(final DataOutputStream out) {
        current = out;
        Thread t = new Thread(new Runnable() {
            @Override public void run() {
                try {
                    Class<?> c = Class.forName("android.hardware.display.DisplayManagerGlobal");
                    Object displays = c.getMethod("getInstance").invoke(null);
                    Method info = c.getMethod("getDisplayInfo", int.class);
                    for (int told = -1; ; SystemClock.sleep(200)) {
                        Object i = info.invoke(displays, 0);
                        int now = i == null ? 0 : i.getClass().getField("rotation").getInt(i);
                        if (out != current) return;
                        if (now == told) continue;
                        out.writeInt(told = now);
                        out.flush();
                    }
                } catch (IOException e) {
                    // The window is gone.
                } catch (ReflectiveOperationException e) {
                    System.err.println("no rotation: " + e);
                }
            }
        });
        t.setDaemon(true);
        t.start();
    }

    private static void handle(int type, int action, int code, int x, int y, int a, int b) {
        if (type == TOUCH) touch(action, code, x, y, a != 0);
        else if (type == KEY) key(action, code, x, a, b);
        else if (type == SCROLL) scroll(x, y, a / 120f, b / 120f);
    }

    private static void send(InputEvent e) {
        try {
            inject.invoke(inputManager, e, 0 /* do not wait */);
        } catch (ReflectiveOperationException x) {
            System.err.println("input not accepted: " + (x.getCause() != null ? x.getCause() : x));
        }
    }

    private static void motion(int action, int source, int tool, long down, long now, int count, int[] id,
            MotionEvent.PointerCoords[] c) {
        MotionEvent.PointerProperties[] p = new MotionEvent.PointerProperties[count];
        for (int i = 0; i < count; i++) {
            p[i] = new MotionEvent.PointerProperties();
            p[i].id = id[i];
            p[i].toolType = tool;
        }
        MotionEvent e = MotionEvent.obtain(down, now, action, count, p, c, 0, 0, 1, 1, 0, 0, source, 0);
        send(e);
        e.recycle();
    }

    private static MotionEvent.PointerCoords at(int x, int y) {
        MotionEvent.PointerCoords c = new MotionEvent.PointerCoords();
        c.x = x;
        c.y = y;
        c.size = 1;
        return c;
    }

    /** One finger changed. `more`: others move at the same moment, and are told of right after. */
    private static void touch(int action, int id, int x, int y, boolean more) {
        long now = SystemClock.uptimeMillis();
        int i = 0;
        while (i < fingers && finger[i] != id) i++;
        if (action == ACTION_DOWN) {
            if (i == MAX_FINGERS) return;
            if (i == fingers) fingers++;
            finger[i] = id;
            if (fingers == 1) touchDown = now;
        } else if (i == fingers) return;
        place[i] = at(x, y);
        place[i].pressure = 1;
        boolean up = action == ACTION_UP;
        if (action == ACTION_MOVE && more) return;
        if (up) place[i].pressure = 0;
        if (fingers > 1 && (action == ACTION_DOWN || up)) action = (action == ACTION_DOWN ? 5 : 6) | i << 8;
        motion(action, SOURCE_TOUCHSCREEN, 1 /* finger */, touchDown, now, fingers, finger, place);
        if (action == ACTION_CANCEL) fingers = 0;
        if (!up) return;
        fingers--;
        for (; i < fingers; i++) {
            finger[i] = finger[i + 1];
            place[i] = place[i + 1];
        }
    }

    private static void scroll(int x, int y, float horizontal, float vertical) {
        long now = SystemClock.uptimeMillis();
        MotionEvent.PointerCoords c = at(x, y);
        c.setAxisValue(AXIS_VSCROLL, vertical);
        c.setAxisValue(AXIS_HSCROLL, horizontal);
        motion(ACTION_SCROLL, SOURCE_MOUSE, 3 /* mouse */, now, now, 1, new int[1],
                new MotionEvent.PointerCoords[] {c});
    }

    private static void key(int action, int code, int scan, int meta, int repeat) {
        long now = SystemClock.uptimeMillis();
        if (code < 0 || code >= keyDown.length) return;
        if (action == ACTION_DOWN && repeat == 0) keyDown[code] = now;
        send(new KeyEvent(keyDown[code], now, action, code, repeat, meta, VIRTUAL_KEYBOARD, scan, 0, SOURCE_KEYBOARD));
    }
}
