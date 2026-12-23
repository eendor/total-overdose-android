// Scene detection and touch controls for TOD.exe.
//
// The game evaluates every input action by name through sub_925210. Hooking
// that one function gives both directions of the touch HUD:
//   * the HUD adds its own analog value and press/release edges to an action,
//     whatever key the player has bound to it;
//   * the set of actions the game asked about tells which controls are live.
//     On foot, driving and menu input are separate state functions in the game,
//     and only the active one runs.
#ifndef TOD_HUD_H
#define TOD_HUD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "x86_state.h"

typedef struct { uint32_t ecx, esp; } TodEntry;

// Generated-code hooks (TOD_*_HOOKS in recomp/recompile.py), guest main thread.
void tod_before_frame(Cpu *cpu);
void tod_after_action(Cpu *cpu, const TodEntry *entry);
void tod_after_cursor(Cpu *cpu);
void tod_video_frame(void);

// tod_aim.c: turns the view towards an enemy while firing. Guest main thread.
void tod_aim_frame(Cpu *cpu, bool firing, uint32_t frame);

typedef enum {
    TOD_SCENE_LOADING, TOD_SCENE_MENU, TOD_SCENE_FOOT, TOD_SCENE_VEHICLE,
    TOD_SCENE_CUTSCENE, TOD_SCENE_VIDEO,
    TOD_SCENE_DIALOG,     // The game waits for a key: tutorial popup, title or message screen.
    TOD_SCENE_COUNT
} TodScene;

// Any thread. Control numbers index the action table; -1 if unknown.
int         tod_control_count(void);
const char *tod_control_name(int control);
int         tod_control_id(const char *name);
void        tod_control_set(int control, float value);
void        tod_control_release_all(void);
// Absolute pointer in guest window pixels, for menus.
void        tod_pointer(float x, float y);
TodScene    tod_scene(void);
const char *tod_scene_name(TodScene scene);
// Bit n is set while the game is reading control n.
uint64_t    tod_live_controls(void);

#endif
