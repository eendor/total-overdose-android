#include "tod_hud.h"
#include "recomp_profile.h"
#include "recomp_runtime.h"
#include "win32_abi.h"

#include <android/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define LOGI(...) recomp_android_log(ANDROID_LOG_INFO, "tod-hud", __VA_ARGS__)

// Which input state reads each action. An action read in more than one state
// carries no group, so it never decides the scene.
enum { G_ANY, G_FOOT, G_VEHICLE, G_MENU, G_CUTSCENE };

static const struct { const char *name; uint8_t group; } kControls[] = {
    // Registered by sub_73ee50 (player) ...
    {"aim_up", G_ANY}, {"aim_down", G_ANY}, {"aim_left", G_ANY}, {"aim_right", G_ANY},
    {"run", G_ANY}, {"run_backwards", G_ANY},
    {"look_up", G_ANY}, {"look_down", G_ANY}, {"look_left", G_ANY}, {"look_right", G_ANY},
    {"jump", G_FOOT}, {"shootdodge", G_FOOT}, {"target_object", G_ANY}, {"headshot", G_ANY},
    {"shoot", G_ANY}, {"use", G_ANY}, {"reload", G_FOOT},
    {"prepare_exit_stunt", G_VEHICLE}, {"do_exit_stunt", G_VEHICLE}, {"use_vehicle", G_ANY},
    {"change_up", G_ANY}, {"change_down", G_ANY},
    {"change_power_up_left", G_ANY}, {"change_power_up_right", G_ANY},
    {"mouse_pos_x", G_ANY}, {"mouse_pos_y", G_ANY},
    {"use_powerup", G_ANY}, {"use_medkit", G_ANY}, {"rewind", G_ANY},
    {"Accelerate", G_VEHICLE}, {"Decelerate", G_VEHICLE},
    {"vehicle_turn_left", G_VEHICLE}, {"vehicle_turn_right", G_VEHICLE},
    {"brake", G_VEHICLE}, {"slide", G_VEHICLE}, {"operate_up", G_VEHICLE}, {"operate_down", G_VEHICLE},
    {"wheelie", G_VEHICLE},
    {"select_handguns", G_ANY}, {"select_rifles", G_ANY}, {"select_shotguns", G_ANY}, {"select_smg", G_ANY},
    {"select_automatics", G_ANY}, {"select_launchers", G_ANY}, {"select_explosives", G_ANY}, {"select_melee", G_ANY},
    // ... and by sub_7559b0 (front end).
    {"menu_up", G_MENU}, {"menu_down", G_MENU}, {"menu_left", G_MENU}, {"menu_right", G_MENU},
    {"menu_select", G_ANY}, {"menu_mouse_select", G_MENU}, {"menu_back", G_MENU},
    {"menu_cancel", G_MENU}, {"menu_show", G_ANY}, {"menu_delete", G_MENU},
    {"cutscene_fast_fwd", G_CUTSCENE}, {"alt_skip", G_ANY}, {"skip_camera_flight", G_ANY},
    // Read by the game-wide handler (sub_72b2d0).
    {"tutorial_skip", G_ANY}, {"pause", G_ANY},
};
#define CONTROLS ((int)(sizeof(kControls) / sizeof(kControls[0])))
_Static_assert(sizeof(kControls) / sizeof(kControls[0]) <= 64, "live mask is 64 bits");

// Globals of TOD.exe (sha256 84c2d453...).
#define G_FRAME_COUNT  0xA3DCE4u   // incremented by sub_93ceb0
#define G_MOUSE_OBJECT 0xA35EACu   // +0x2c/+0x30 client, +0x34/+0x38 accumulated position

typedef struct { float value, peak; bool press, release; } Touch;
typedef struct { float value; bool pressed, released; } Applied;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static Touch touch[64];
static bool pointer_moved, pointer_set;
static float pointer_x, pointer_y;

// Guest main thread only.
static Applied applied[64];
static uint32_t frame, last_read[64], last_video;
static uint32_t cached_name[512];
static int16_t cached_control[512];

static _Atomic uint64_t live_controls;
static _Atomic int current_scene = TOD_SCENE_LOADING;

int tod_control_count(void) { return CONTROLS; }
const char *tod_control_name(int control) {
    return control >= 0 && control < CONTROLS ? kControls[control].name : "";
}
int tod_control_id(const char *name) {
    for (int i = 0; name && i < CONTROLS; ++i)
        if (!strcasecmp(kControls[i].name, name)) return i;
    return -1;
}
TodScene tod_scene(void) { return (TodScene)atomic_load(&current_scene); }
uint64_t tod_live_controls(void) { return atomic_load(&live_controls); }
const char *tod_scene_name(TodScene scene) {
    static const char *const names[] = {"loading", "menu", "foot", "vehicle", "cutscene", "video", "dialog"};
    return (unsigned)scene < TOD_SCENE_COUNT ? names[scene] : "?";
}

void tod_control_set(int control, float value) {
    if (control < 0 || control >= CONTROLS) return;
    value = value > 1 ? 1 : value > 0 ? value : 0;
    pthread_mutex_lock(&lock);
    Touch *t = &touch[control];
    if (value > 0 && t->value == 0) { t->press = true; t->peak = 0; }
    if (value == 0 && t->value > 0) t->release = true;
    if (value > t->peak) t->peak = value;
    t->value = value;
    pthread_mutex_unlock(&lock);
}

void tod_control_release_all(void) {
    for (int i = 0; i < CONTROLS; ++i) tod_control_set(i, 0);
}

void tod_pointer(float x, float y) {
    pthread_mutex_lock(&lock);
    pointer_x = x;
    pointer_y = y;
    pointer_moved = pointer_set = true;
    pthread_mutex_unlock(&lock);
}

static bool recent(int control, uint32_t frames) {
    return last_read[control] && frame - last_read[control] <= frames;
}

static bool group_active(int group, uint32_t frames) {
    for (int i = 0; i < CONTROLS; ++i)
        if (kControls[i].group == group && recent(i, frames)) return true;
    return false;
}

static TodScene detect_scene(void) {
    enum { WINDOW = 4 };
    if (last_video && frame - last_video <= WINDOW) return TOD_SCENE_VIDEO;
    if (group_active(G_MENU, WINDOW)) return TOD_SCENE_MENU;
    if (group_active(G_CUTSCENE, WINDOW)) return TOD_SCENE_CUTSCENE;
    if (group_active(G_VEHICLE, WINDOW)) return TOD_SCENE_VEHICLE;
    if (group_active(G_FOOT, WINDOW)) return TOD_SCENE_FOOT;
    // Play is frozen but the game still polls a key that dismisses something:
    // sub_72c650 turns tutorial_skip into event 0x443, which closes HUD_tutorial;
    // sub_723280 turns menu_select into 0x452 for the title and message screens.
    static int tutorial = -1, select = -1;
    if (tutorial < 0) { tutorial = tod_control_id("tutorial_skip"); select = tod_control_id("menu_select"); }
    if (recent(tutorial, WINDOW) || recent(select, WINDOW)) return TOD_SCENE_DIALOG;
    return TOD_SCENE_LOADING;
}

void tod_video_frame(void) { last_video = frame ? frame : 1; }

// The game marks some cutscenes and camera flights as not skippable and then
// ignores the skip key (sub_7553f0, sub_755550 test +200 of the front-end input
// node, which sub_7e1690 and sub_7dc8f0 clear). A tap on one asks to skip it.
static void allow_skip(void) {
    static int ids[3] = { -1 };
    if (ids[0] < 0) {
        ids[1] = tod_control_id("alt_skip");
        ids[2] = tod_control_id("skip_camera_flight");
        ids[0] = tod_control_id("cutscene_fast_fwd");
    }
    bool pressed = false;
    for (int i = 0; i < 3; ++i) pressed |= applied[ids[i]].pressed && recent(ids[i], 8);
    if (!pressed) return;
    static const uint32_t path[] = { 24, 596, 24, 48, 24 };
    uint32_t at = recomp_read32(0xA3B58Cu);
    for (unsigned i = 0; at && i < sizeof(path) / sizeof(path[0]); ++i) at = recomp_read32(at + path[i]);
    if (!at || recomp_read32(at + 200)) return;
    recomp_write32(at + 200, 1);
    LOGI("skip forced (frame %u)", frame);
}

// sub_925170 feeds only the cursor pictures (sub_769270, sub_6ae870); what a tap
// hits is worked out from the mouse object. A finger needs no cursor, so draw it
// off the screen.
void tod_after_cursor(Cpu *cpu) { cpu->eax = (uint32_t)-4000; }

void tod_before_frame(Cpu *cpu) {
    void win32_set_cursor_pos(int32_t x, int32_t y);
    TodScene scene = detect_scene();
    if (atomic_exchange(&current_scene, scene) != (int)scene)
        LOGI("scene %s (frame %u)", tod_scene_name(scene), frame);
    uint64_t live = 0;
    for (int i = 0; i < CONTROLS; ++i) if (recent(i, 8)) live |= UINT64_C(1) << i;
    atomic_store(&live_controls, live);
    ++frame;

    pthread_mutex_lock(&lock);
    for (int i = 0; i < CONTROLS; ++i) {
        Touch *t = &touch[i];
        // A tap shorter than a frame still lasts one frame: the release waits.
        if (t->press) {
            applied[i] = (Applied){ t->peak, true, false };
            t->press = false;
        } else {
            applied[i] = (Applied){ t->value, false, t->release };
            t->release = false;
        }
    }
    // Menus test the position every frame, so hold it there until the next tap.
    bool moved = pointer_moved || (pointer_set && scene == TOD_SCENE_MENU);
    float x = pointer_x, y = pointer_y;
    pointer_moved = false;
    pthread_mutex_unlock(&lock);
    allow_skip();
    static int shoot = -1;
    if (shoot < 0) shoot = tod_control_id("shoot");
    if (scene == TOD_SCENE_FOOT) tod_aim_frame(cpu, applied[shoot].value > 0, frame);
    if (moved) {
        win32_set_cursor_pos((int32_t)x, (int32_t)y);
        uint32_t mouse = recomp_read32(G_MOUSE_OBJECT);
        if (mouse) {
            recomp_write32(mouse + 0x2c, (uint32_t)(int32_t)x);
            recomp_write32(mouse + 0x30, (uint32_t)(int32_t)y);
            recomp_write32(mouse + 0x34, (uint32_t)(int32_t)x);
            recomp_write32(mouse + 0x38, (uint32_t)(int32_t)y);
        }
    }
}

static int control_named(uint32_t name) {
    unsigned slot = (name >> 2 ^ name >> 11) % 512u;
    if (cached_name[slot] != name) {
        cached_name[slot] = name;
        cached_control[slot] = (int16_t)tod_control_id((const char *)recomp_ptr(name));
    }
    return cached_control[slot];
}

// thiscall sub_925210(set, index, float *value, float *shaped, bool *pressed, bool *released)
void tod_after_action(Cpu *cpu, const TodEntry *entry) {
    (void)cpu;
    uint32_t set = entry->ecx, index = recomp_read32(entry->esp + 4);
    if (index >= recomp_read32(set + 0x54)) return;
    uint32_t action = recomp_read32(set + 0x50) + index * 0x20u;
    uint32_t name = recomp_read32(action + 4);
    if (!name) return;
    int control = control_named(name);
    static int trace = -1;
    if (trace < 0) trace = getenv("TOD_TRACE_HUD") != NULL;
    if (trace) {
        static uint32_t seen[1024];
        static unsigned count;
        unsigned i = 0;
        while (i < count && seen[i] != name) ++i;
        if (i == count && count < 1024) {
            seen[count++] = name;
            char keys[160] = "";
            size_t used = 0;
            uint32_t list = recomp_read32(action + 0x10), n = recomp_read32(action + 0x14);
            for (uint32_t k = 0; k < n && used < sizeof(keys) - 24; ++k) {
                uint32_t key = recomp_read32(list + 4 * k);
                used += (size_t)snprintf(keys + used, sizeof(keys) - used, " %u:%#x",
                                         recomp_read32(key + 0x58), recomp_read32(key + 0x50));
            }
            LOGI("action %u '%s' control %d keys%s (frame %u)", index,
                 (const char *)recomp_ptr(name), control, keys, frame);
        }
    }
    if (control < 0) return;
    last_read[control] = frame ? frame : 1;
    const Applied *a = &applied[control];
    uint32_t value = recomp_read32(entry->esp + 8), shaped = recomp_read32(entry->esp + 12);
    if (a->value > 0) {
        if (recomp_read_f32(value) < a->value) recomp_write_f32(value, a->value);
        if (recomp_read_f32(shaped) < a->value) recomp_write_f32(shaped, a->value);
    }
    if (a->pressed) recomp_write8(recomp_read32(entry->esp + 16), 1);
    if (a->released) recomp_write8(recomp_read32(entry->esp + 20), 1);
}
