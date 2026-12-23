// JNI bridge between org.totaloverdose.recomp and the recompiled game.
#include <jni.h>
#include <android/native_window_jni.h>
#include <stdio.h>
#include <stdlib.h>

#include "gles_platform.h"
#include "hardware_input.h"
#include "recomp_diag.h"
#include "recomp_profile.h"
#include "recomp_runtime.h"
#include "tod_hud.h"
#include "win32_archive.h"

int         recomp_boot(const char *exe_path);
const char *recomp_stop_reason_name(void);
const char *recomp_stop_detail_text(void);
void        win32_set_install_dir(const char *path);
void        win32_set_runtime_dir(const char *path);
void        win32_set_module_path(const char *path);
void        win32_set_window_active(bool active);
void        win32_set_sound_paused(bool paused);
void        d3d_set_fps_limit(int fps);
void        d3d_reset_frame_clock(void);
void        d3d_set_stretch_to_fill(bool stretch);

#define JNI(ret, name, ...) JNIEXPORT ret JNICALL \
    Java_org_totaloverdose_recomp_Native_##name(JNIEnv *env, jclass clazz, ##__VA_ARGS__)
#define UNUSED (void)env, (void)clazz

JNI(void, setSurface, jobject surface) {
    (void)clazz;
    ANativeWindow *window = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    gles_set_window(window);
    if (window) ANativeWindow_release(window);
}

JNI(void, setActive, jboolean active) {
    UNUSED;
    if (!active) {
        tod_control_release_all();
        recomp_hardware_reset();
    }
    d3d_reset_frame_clock();
    win32_set_window_active(active == JNI_TRUE);
    win32_set_sound_paused(active != JNI_TRUE);
}

JNI(void, setFpsLimit, jint fps) { UNUSED; d3d_set_fps_limit(fps); }
JNI(void, setRenderScale, jint percent) { UNUSED; gles_set_render_scale(percent); }

JNI(jint, controlId, jstring name) {
    (void)clazz;
    const char *text = (*env)->GetStringUTFChars(env, name, NULL);
    if (!text) return -1;
    int id = tod_control_id(text);
    (*env)->ReleaseStringUTFChars(env, name, text);
    return id;
}
JNI(void, control, jint id, jfloat value) { UNUSED; tod_control_set(id, value); }
JNI(void, releaseAll) { UNUSED; tod_control_release_all(); }
JNI(jint, scene) { UNUSED; return tod_scene(); }
JNI(jlong, liveControls) { UNUSED; return (jlong)tod_live_controls(); }
JNI(jlong, frameAgeMs) { UNUSED; return recomp_diag_frame_age_ms(); }
JNI(jint, fpsX10) { UNUSED; return recomp_diag_live_fps_x10(); }

// Surface pixels to the game's window, through the presented letterbox.
JNI(void, pointer, jfloat x, jfloat y) {
    UNUSED;
    GlesFrame frame = gles_presented_frame();
    if (frame.destination.right <= frame.destination.left) return;  // nothing presented yet
    GlesPixel at = gles_frame_map_point(frame, x, y);
    tod_pointer((float)at.x, (float)at.y);
}

JNI(void, key, jint dik, jboolean down) {
    UNUSED;
    recomp_hardware_key((unsigned)dik, down == JNI_TRUE, 0);
}
JNI(void, mouseMove, jint dx, jint dy, jint wheel) {
    UNUSED;
    recomp_hardware_mouse_move(dx, dy, wheel, 0);
}
JNI(void, mouseButton, jint button, jboolean down) {
    UNUSED;
    recomp_hardware_mouse_button((unsigned)button, down == JNI_TRUE, 0);
}
JNI(void, flushDiagnostics) { UNUSED; recomp_diag_flush(); }

JNI(void, openLog, jstring path) {
    (void)clazz;
    const char *text = (*env)->GetStringUTFChars(env, path, NULL);
    if (!text) return;
    recomp_log_open(text);
    (*env)->ReleaseStringUTFChars(env, path, text);
}
JNI(void, log, jstring line) {
    (void)clazz;
    const char *text = (*env)->GetStringUTFChars(env, line, NULL);
    if (!text) return;
    recomp_android_log(4, "app", "%s", text);
    (*env)->ReleaseStringUTFChars(env, line, text);
}

// Runs the game on the calling thread; returns why it stopped.
JNI(jstring, boot, jstring exe_path, jstring install_dir, jstring state_dir, jstring expansion) {
    (void)clazz;
    if (expansion) {
        const char *path = (*env)->GetStringUTFChars(env, expansion, NULL);
        const char *problem = path ? win32_package_open(path) : "no memory";
        if (path) (*env)->ReleaseStringUTFChars(env, expansion, path);
        if (problem) return (*env)->NewStringUTF(env, problem);
    }
    const char *exe = (*env)->GetStringUTFChars(env, exe_path, NULL);
    const char *dir = exe ? (*env)->GetStringUTFChars(env, install_dir, NULL) : NULL;
    const char *state = dir ? (*env)->GetStringUTFChars(env, state_dir, NULL) : NULL;
    if (!state) {
        if (dir) (*env)->ReleaseStringUTFChars(env, install_dir, dir);
        if (exe) (*env)->ReleaseStringUTFChars(env, exe_path, exe);
        return NULL;
    }
    win32_set_install_dir(dir);
    win32_set_runtime_dir(state);
    win32_set_module_path(exe);
    gles_latch_mobile_mode();
    d3d_set_stretch_to_fill(true);  // no black bars on phones
    d3d_set_fps_limit(60);          // steps down to a steady 30 if needed
    int stopped = recomp_boot(exe);
    recomp_diag_record_stop(recomp_stop_reason_name(), recomp_stop_detail_text());
    char report[1024];
    snprintf(report, sizeof(report), "%s\n%s: %s", stopped ? "stopped early" : "exited",
             recomp_stop_reason_name(), recomp_stop_detail_text());
    (*env)->ReleaseStringUTFChars(env, state_dir, state);
    (*env)->ReleaseStringUTFChars(env, install_dir, dir);
    (*env)->ReleaseStringUTFChars(env, exe_path, exe);
    return (*env)->NewStringUTF(env, report);
}
