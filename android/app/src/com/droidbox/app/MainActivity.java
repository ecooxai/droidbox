package com.droidbox.app;

import android.app.NotificationManager;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.graphics.Color;
import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;
import android.window.OnBackInvokedDispatcher;
import java.io.IOException;
import java.nio.file.Files;

/** The guest's screen. */
public final class MainActivity extends Activity implements SurfaceHolder.Callback, View.OnTouchListener {
    private static final int SLEEP = 223, WAKE = 224;

    private final Handler handler = new Handler(Looper.getMainLooper());
    private Guest guest;
    private TextView text;
    private volatile boolean working; // the thread that installs and starts
    private volatile String message;  // from it
    private boolean wasRunning;
    private volatile boolean refused; // it did not start
    private boolean settingsOpen, mayNotify;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        guest = new Guest(this);
        guest.serve();
        SurfaceView screen = new SurfaceView(this);
        screen.getHolder().addCallback(this);
        screen.setOnTouchListener(this);
        text = new TextView(this);
        text.setTextColor(Color.WHITE);
        text.setBackgroundColor(Color.BLACK);
        text.setTextSize(16);
        text.setGravity(Gravity.CENTER);
        text.setPadding(48, 48, 48, 48);
        FrameLayout all = new FrameLayout(this);
        all.addView(screen);
        all.addView(text);
        setContentView(all);
        getWindow().setDecorFitsSystemWindows(false); // the guest draws the bars
        WindowManager.LayoutParams p = getWindow().getAttributes();
        p.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        getWindow().setAttributes(p);
        if (Build.VERSION.SDK_INT >= 33)
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::onBackPressed);
        message = "";
        requestPermissions(Guest.PERMISSIONS, 1); // goes on in onRequestPermissionsResult
    }

    @Override public void onBackPressed() {
        if (Native.state() == Native.SHOWN) press(KeyEvent.KEYCODE_BACK);
        else finish();
    }

    private void explainLimit() {
        message = "";
        String how = Build.VERSION.SDK_INT >= 34
                ? "In the phone's developer options, turn on “Disable child process restrictions”, then come back.\n\n"
                  + "Developer options appear after you touch the build number in “About phone” seven times."
                : "This version of Android has no switch for that. With a computer:\n\n"
                  + "adb shell settings put global settings_enable_monitor_phantom_procs false";
        new AlertDialog.Builder(this).setTitle("One setting first")
                .setMessage("Android inside droidbox is about 60 processes. The phone ends processes of apps when there are more than 32, "
                        + "and Android would stop in the middle of something.\n\n" + how)
                .setCancelable(false)
                .setPositiveButton("Open settings", (d, w) -> {
                    settingsOpen = true;
                    boolean there = Settings.Global.getInt(getContentResolver(), Settings.Global.DEVELOPMENT_SETTINGS_ENABLED, 0) != 0;
                    startActivity(new Intent(there ? Settings.ACTION_APPLICATION_DEVELOPMENT_SETTINGS
                            : Settings.ACTION_DEVICE_INFO_SETTINGS)); // where the build number is
                })
                .setNegativeButton("Start anyway", (d, w) -> begin()).show();
    }

    @Override protected void onResume() {
        super.onResume();
        if (!settingsOpen) return;
        settingsOpen = false;
        if (guest.limited()) explainLimit();
        else begin();
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        GuestService.channel(this); // for apps like the one without root, this makes the phone ask about notifications
        if (guest.limited()) explainLimit();
        else begin();
    }

    @Override public void onWindowFocusChanged(boolean has) {
        super.onWindowFocusChanged(has);
        if (!has) return;
        boolean may = getSystemService(NotificationManager.class).areNotificationsEnabled();
        if (may && !mayNotify && GuestService.on) GuestService.run(this); // it could not show its button before
        mayNotify = may;
        WindowInsetsController c = getWindow().getInsetsController();
        c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        c.hide(WindowInsets.Type.systemBars());
    }

    private void begin() {
        if (working) return;
        working = true;
        refused = GuestService.ending = false;
        message = "Android is starting…";
        Rect size = getWindowManager().getMaximumWindowMetrics().getBounds();
        boolean turned = (getDisplay().getRotation() & 1) != 0; // the guest gets the size of the phone held as it is meant to be
        int width = turned ? size.height() : size.width(), height = turned ? size.width() : size.height();
        int dpi = getResources().getConfiguration().densityDpi, fps = Math.round(getDisplay().getRefreshRate());
        new Thread(() -> {
            try {
                guest.install(percent -> message = "Android is being unpacked: " + percent + " %");
                guest.writeScript(width, height, dpi, fps);
                message = "Android is starting…" + (guest.asksRoot ? "\n\nIf you are asked, allow root for droidbox." : "");
                if (Native.state() == 0 && !guest.start()) {
                    refused = true;
                    stopService(new Intent(this, GuestService.class));
                    message = guest.refusal() + log();
                }
            } catch (IOException e) {
                message = "Android could not be unpacked:\n" + e.getMessage();
            }
            working = false;
        }).start();
    }

    private final Runnable look = new Runnable() {
        @Override public void run() {
            int state = Native.state();
            if (state == Native.SHOWN) {
                text.setVisibility(View.GONE);
                turn();
            } else {
                text.setVisibility(View.VISIBLE);
                if (wasRunning && state == 0) message = "Android has ended.\n" + (GuestService.ending ? "" : log() + "\n") + "\nTouch to start it again.";
                else if (state == Native.RUNS) message = "Android is starting…";
                if (!message.contentEquals(text.getText())) {
                    text.setText(message);
                    text.setTextIsSelectable(refused); // to copy the commands; otherwise the first touch would only select
                    text.setClickable(true);
                }
            }
            if (state != 0) {
                wasRunning = true;
                refused = false;
                if (!GuestService.on && !GuestService.ending) GuestService.run(MainActivity.this); // also when it was started from a computer
            }
            handler.postDelayed(this, state == Native.SHOWN ? 1000 : 300);
        }
    };

    /** Turns with the guest: an app there that wants the screen wide gets the phone's screen wide. */
    private void turn() {
        int t = Native.turn();
        if (t < 0) return;
        final int up = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT, down = ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT,
                left = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE, right = ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE;
        int want = (t < 4 ? new int[] {up, left, down, right} : new int[] {left, down, right, up})[t & 3];
        if (getRequestedOrientation() != want) setRequestedOrientation(want);
    }

    private String log() {
        try {
            String s = new String(Files.readAllBytes(guest.log.toPath())).trim();
            return s.substring(Math.max(0, s.length() - 500));
        } catch (IOException e) {
            return "";
        }
    }

    @Override protected void onStart() {
        super.onStart();
        handler.post(look);
        Native.onTurned = () -> handler.post(this::turn);
        text.setOnClickListener(v -> {
            if (!wasRunning || Native.state() != 0) return;
            wasRunning = false;
            GuestService.run(this);
            begin();
        });
        press(WAKE);
    }

    @Override protected void onStop() {
        super.onStop();
        handler.removeCallbacks(look);
        Native.onTurned = null;
        press(SLEEP); // nothing is drawn for a screen that nobody sees; sound goes on
    }

    private static void press(int code) {
        Native.key(KeyEvent.ACTION_DOWN, code, 0, 0, 0);
        Native.key(KeyEvent.ACTION_UP, code, 0, 0, 0);
    }

    @Override public void surfaceCreated(SurfaceHolder h) {}
    @Override public void surfaceChanged(SurfaceHolder h, int format, int width, int height) {
        Native.surface(h.getSurface(), width, height);
    }
    @Override public void surfaceDestroyed(SurfaceHolder h) { Native.surface(null, 0, 0); }

    @Override public boolean onTouch(View v, MotionEvent e) {
        int action = e.getActionMasked(), i = e.getActionIndex(), n = e.getPointerCount();
        switch (action) {
        case MotionEvent.ACTION_MOVE:
            for (int k = 0; k < n; k++) Native.touch(2, e.getPointerId(k), e.getX(k), e.getY(k), k < n - 1);
            break;
        case MotionEvent.ACTION_DOWN:
        case MotionEvent.ACTION_POINTER_DOWN: Native.touch(0, e.getPointerId(i), e.getX(i), e.getY(i), false); break;
        case MotionEvent.ACTION_UP:
        case MotionEvent.ACTION_POINTER_UP: Native.touch(1, e.getPointerId(i), e.getX(i), e.getY(i), false); break;
        case MotionEvent.ACTION_CANCEL: Native.touch(3, e.getPointerId(0), e.getX(), e.getY(), false); break;
        default: return false;
        }
        return true;
    }

    /** Volume and power stay the phone's; the rest of a keyboard is for the guest. */
    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        int code = e.getKeyCode();
        if (e.isSystem() || Native.state() != Native.SHOWN) return super.dispatchKeyEvent(e);
        Native.key(e.getAction(), code, e.getScanCode(), e.getMetaState(), e.getRepeatCount());
        return true;
    }
}
