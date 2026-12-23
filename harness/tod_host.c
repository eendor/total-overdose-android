// Boots the recompiled game on Linux and drives it from a script on stdin.
//
//   sleep MS            wait
//   scene NAME MS       wait until the scene is NAME, fail after MS
//   set CONTROL VALUE   hold an action (0 releases)
//   tap CONTROL [MS]    press and release
//   ptr X Y             move the menu pointer
//   key DIK [MS]        press and release a keyboard key
//   move DX DY          relative mouse motion
//   shot FILE           write the next presented frame as PPM
//   state               print scene, live controls, frame and audio counters
//   peek ADDR [N]       print N guest dwords
//   quit                exit with status 0
#define _GNU_SOURCE
#include "gles_platform.h"
#include "hardware_input.h"
#include "recomp_runtime.h"
#include "tod_hud.h"

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int  recomp_boot(const char *exe_path);
const char *recomp_stop_reason_name(void);
const char *recomp_stop_detail_text(void);
void win32_set_install_dir(const char *path);
void win32_set_runtime_dir(const char *path);
void win32_set_module_path(const char *path);
void d3d_set_fps_limit(int fps);
void d3d_set_stretch_to_fill(bool stretch);
extern _Atomic unsigned long harness_audio_frames, harness_audio_loud;

static void nap(int ms) { usleep((useconds_t)ms * 1000u); }

static void print_state(void) {
    printf("state scene=%s frame=%u audio=%lu loud=%lu live=", tod_scene_name(tod_scene()),
           recomp_mem_base ? recomp_read32(0xA3DCE4u) : 0, harness_audio_frames, harness_audio_loud);
    uint64_t live = tod_live_controls();
    for (int i = 0; i < tod_control_count(); ++i)
        if (live >> i & 1) printf("%s,", tod_control_name(i));
    printf("\n");
}

static void *script(void *unused) {
    (void)unused;
    char line[512];
    int status = 0;
    while (fgets(line, sizeof(line), stdin)) {
        char cmd[32] = "", a[256] = "", b[64] = "";
        sscanf(line, "%31s %255s %63s", cmd, a, b);
        if (!cmd[0] || cmd[0] == '#') continue;
        printf("> %s", line);
        if (!strcmp(cmd, "sleep")) nap(atoi(a));
        else if (!strcmp(cmd, "scene")) {
            int left = atoi(b);
            while (strcmp(tod_scene_name(tod_scene()), a) && left > 0) { nap(20); left -= 20; }
            if (left <= 0) { printf("FAIL scene %s not reached\n", a); print_state(); status = 2; break; }
        }
        else if (!strcmp(cmd, "set") || !strcmp(cmd, "tap")) {
            int id = tod_control_id(a);
            if (id < 0) { printf("FAIL unknown control %s\n", a); status = 2; break; }
            if (!strcmp(cmd, "set")) tod_control_set(id, strtof(b, NULL));
            else { tod_control_set(id, 1); nap(b[0] ? atoi(b) : 80); tod_control_set(id, 0); }
        }
        else if (!strcmp(cmd, "ptr")) tod_pointer(strtof(a, NULL), strtof(b, NULL));
        else if (!strcmp(cmd, "move")) recomp_hardware_mouse_move(atoi(a), atoi(b), 0, 0);
        else if (!strcmp(cmd, "key")) {
            unsigned dik = (unsigned)strtoul(a, NULL, 0);
            recomp_hardware_key(dik, true, 0); nap(b[0] ? atoi(b) : 80); recomp_hardware_key(dik, false, 0);
        }
        else if (!strcmp(cmd, "shot")) { gles_request_shot(a); nap(50); while (gles_shot_pending()) nap(5); }
        else if (!strcmp(cmd, "state")) print_state();
        else if (!strcmp(cmd, "peek")) {
            // "0xA3B75C>0x18>0x40" follows pointers.
            char *next; uint32_t at = (uint32_t)strtoul(a, &next, 0), n = b[0] ? (uint32_t)atoi(b) : 1;
            while (*next == '>') at = recomp_read32(at) + (uint32_t)strtoul(next + 1, &next, 0);
            printf("%08x: ", at);
            for (uint32_t i = 0; i < n; ++i) printf("%08x ", recomp_read32(at + 4 * i));
            printf("\n");
        }
        else if (!strcmp(cmd, "quit")) break;
        else { printf("FAIL unknown command %s\n", cmd); status = 2; break; }
    }
    printf("script finished (%d)\n", status);
    fflush(stdout);
    _exit(status);
}

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: tod_host INSTALL_DIR STATE_DIR < script\n"); return 1; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    char exe[1024];
    snprintf(exe, sizeof(exe), "%s/TOD.exe", argv[1]);
    win32_set_install_dir(argv[1]);
    win32_set_runtime_dir(argv[2]);
    win32_set_module_path(exe);
    d3d_set_stretch_to_fill(true);   // same presentation as the app
    d3d_set_fps_limit(60);
    pthread_t thread;
    pthread_create(&thread, NULL, script, NULL);
    int result = recomp_boot(exe);
    print_state();
    printf("STOPPED %s: %s\n", recomp_stop_reason_name(), recomp_stop_detail_text());
    fflush(stdout);
    _exit(result ? 3 : 0);
}
