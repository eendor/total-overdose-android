package org.totaloverdose.recomp;

import android.view.Surface;

/** Entry points of librecompjni.so (jni_boot.c). */
final class Native {
    private Native() {}
    static { System.loadLibrary("recompjni"); }

    // TodScene in tod_hud.h.
    static final int LOADING = 0, MENU = 1, FOOT = 2, VEHICLE = 3, CUTSCENE = 4, VIDEO = 5, DIALOG = 6;

    /** Runs the game; returns the reason when it stops. Call once per process. */
    static native String boot(String exe, String installDir, String stateDir, String expansion);
    static native void setSurface(Surface surface);
    static native void setActive(boolean active);
    static native void setFpsLimit(int fps);
    static native void setRenderScale(int percent);

    static native int controlId(String name);
    static native void control(int id, float value);
    static native void releaseAll();
    static native int scene();
    static native long liveControls();
    /** Surface pixels; positions the game's menu cursor. */
    static native void pointer(float x, float y);

    static native void key(int dik, boolean down);
    static native void mouseMove(int dx, int dy, int wheel);
    static native void mouseButton(int button, boolean down);
    static native long frameAgeMs();
    static native int fpsX10();
    static native void flushDiagnostics();
    static native void openLog(String path);
    static native void log(String line);
}
