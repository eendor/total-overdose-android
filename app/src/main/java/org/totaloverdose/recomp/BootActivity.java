package org.totaloverdose.recomp;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Process;
import android.system.Os;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;

/** Installs the user's game files on first run, then hosts the game and its HUD. */
public final class BootActivity extends Activity implements SurfaceHolder.Callback {
    private static final int PICK_FOLDER = 1;
    // The guest lives in process globals: it can start once per process.
    private static boolean started;

    private FrameLayout root;
    private HudView hud;
    private boolean resumed, copying;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Build.VERSION.SDK_INT >= 28)
            getWindow().getAttributes().layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        setContentView(root);
        if (started) showGame();
        else check();
    }

    private void check() {
        showMessage("Checking game files…", null);
        new Thread(() -> {
            String problem = GameData.problem(this);
            runOnUiThread(() -> {
                if (isDestroyed()) return;
                if (problem == null) showGame();
                else showSetup(problem);
            });
        }, "check").start();
    }

    private TextView showMessage(String text, View extra) {
        root.removeAllViews();
        hud = null;
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER);
        int pad = Math.round(24 * getResources().getDisplayMetrics().density);
        box.setPadding(pad, pad, pad, pad);
        TextView view = new TextView(this);
        view.setText(text);
        view.setTextSize(16);
        view.setTextColor(Color.WHITE);
        view.setGravity(Gravity.CENTER);
        box.addView(view);
        if (extra != null) {
            LinearLayout.LayoutParams at = new LinearLayout.LayoutParams(-2, -2);
            at.topMargin = pad;
            box.addView(extra, at);
        }
        root.addView(box, new FrameLayout.LayoutParams(-1, -1));
        return view;
    }

    private void showSetup(String problem) {
        Button pick = new Button(this);
        pick.setText("Choose game folder");
        pick.setOnClickListener(v -> {
            try {
                startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK_FOLDER);
            } catch (ActivityNotFoundException e) {
                showSetup("This device has no folder picker. Copy the files over USB instead.");
            }
        });
        showMessage(problem + "\n\nChoose the PC game folder that contains TOD.exe (about 1.7 GB is copied),"
            + "\nor copy the .obb file to\n" + getObbDir(), pick);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        Uri tree = data != null ? data.getData() : null;
        if (request != PICK_FOLDER || result != RESULT_OK || tree == null || copying) return;
        copying = true;
        TextView text = showMessage("Copying…", null);
        long[] shown = {0};
        new Thread(() -> {
            String error = null;
            try {
                GameData.copyFrom(this, tree, (done, total, file) -> {
                    long now = System.nanoTime();
                    if (now - shown[0] < 200_000_000L) return;
                    shown[0] = now;
                    String line = "Copying " + file + "\n" + (done >> 20) + " / " + (total >> 20) + " MB";
                    runOnUiThread(() -> text.setText(line));
                });
            } catch (Exception e) {
                error = e.getMessage() != null ? e.getMessage() : e.toString();
            }
            String problem = error;
            runOnUiThread(() -> {
                copying = false;
                if (isDestroyed()) return;
                if (problem == null) check();
                else showSetup(problem);
            });
        }, "copy").start();
    }

    private void showGame() {
        root.removeAllViews();
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        root.addView(surface, new FrameLayout.LayoutParams(-1, -1));
        hud = new HudView(this);
        root.addView(hud, new FrameLayout.LayoutParams(-1, -1));
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            if (hud != null) hud.setCutout(insets);
            return insets;
        });
        root.requestApplyInsets();
        hideBars();
        Native.setActive(resumed && hasWindowFocus());
    }

    private void start() {
        if (started) return;
        started = true;
        File state = new File(getFilesDir(), "state");
        if (!state.isDirectory() && !state.mkdirs()) {
            showMessage("Cannot create " + state, null);
            return;
        }
        // adb pull /sdcard/Android/data/org.totaloverdose.recomp/files/logs
        File logs = new File(getExternalFilesDir(null), "logs");
        if (logs.isDirectory() || logs.mkdirs()) Native.openLog(new File(logs, "game.log").getPath());
        Native.log(Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE
            + ", " + root.getWidth() + "x" + root.getHeight());
        Thread.UncaughtExceptionHandler next = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, error) -> {
            Native.log("Java crash in " + thread.getName() + "\n" + android.util.Log.getStackTraceString(error));
            if (next != null) next.uncaughtException(thread, error);
        });
        // Logs each input action the first time the game reads it.
        try { Os.setenv("TOD_TRACE_HUD", "1", true); } catch (android.system.ErrnoException e) { Native.log("setenv: " + e); }
        String exe = GameData.exe(this).getPath(), dir = GameData.dir(this).getPath();
        File obb = GameData.expansion(this);
        Native.log(obb == null ? "Game data: folder" : "Game data: " + obb.getName());
        new Thread(null, () -> {
            String why = Native.boot(exe, dir, state.getPath(), obb == null ? null : obb.getPath());
            Native.log("Game ended: " + why);
            runOnUiThread(() -> {
                if (why != null && why.startsWith("exited")) {
                    finishAndRemoveTask();
                    Process.killProcess(Process.myPid());
                } else if (!isDestroyed()) {
                    showMessage("The game stopped.\n\n" + why, null);
                }
            });
        }, "guest", 16L << 20).start();
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {}
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        // The first surface can still be portrait while the display rotates.
        if (width < height) return;
        // Lets a 90/120 Hz display pick a refresh rate 60 FPS divides evenly.
        if (Build.VERSION.SDK_INT >= 30)
            holder.getSurface().setFrameRate(60, android.view.Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
        Native.setSurface(holder.getSurface());
        start();
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { Native.setSurface(null); }

    @Override protected void onResume() { super.onResume(); resumed = true; active(); }
    @Override protected void onPause() {
        resumed = false;
        active();
        if (started) Native.flushDiagnostics();
        super.onPause();
    }
    @Override public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (focus) hideBars();
        active();
    }
    private void active() {
        if (hud == null) return;
        boolean on = resumed && hasWindowFocus();
        Native.log(on ? "active" : "paused");
        Native.setActive(on);
        if (!on) hud.cancelTouches();
    }

    private void hideBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController bars = getWindow().getInsetsController();
            if (bars == null) return;
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            bars.hide(WindowInsets.Type.systemBars());
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    // Hardware keyboard and mouse go to the game's DirectInput devices.
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (hud != null) {
            int code = event.getKeyCode();
            boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
            if (code == KeyEvent.KEYCODE_BACK) {
                if (down && event.getRepeatCount() == 0) hud.back();
                return true;
            }
            int dik = HardwareKeys.isHardware(event) ? HardwareKeys.directInputCode(code) : 0;
            if (dik != 0) {
                if (event.getRepeatCount() == 0) Native.key(dik, down);
                return true;
            }
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (hud != null && event.isFromSource(InputDevice.SOURCE_MOUSE)) {
            hud.mouse(event);
            return true;
        }
        return super.dispatchGenericMotionEvent(event);
    }
}
