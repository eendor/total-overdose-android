// Aim assist for touch: while FIRE is held on foot, turn the camera until the
// crosshair is on the nearest enemy to it.
//
// The game has a console auto-aim (sub_7b1b80), but only homing shots and one
// special move ask for it; plain shots go where the crosshair points. So this
// steers the crosshair, through the same mouse input the player's thumb uses.
//
// Facts used, from TOD.exe (sha256 84c2d453...):
//   [0xA3B58C]+24 -> globals: +608 camera, +620 target registry, +636 sight checks
//   [0xA3B590]+24 -> +132 player
//   registry +24 -> +12 -> array of target lists, indexed by the faction of the
//     asker (field 680); walked by sub_7ae1e0. The dead leave the list (5d6b70).
//   entry -> field 6 -> field 4 = the node to aim at (sub_7ae1e0, sub_7ae410)
//   the crosshair is drawn at (0.15, 0.66, 5.5) in camera space (sub_6dc260)
//   sight check: method -6 of +636 with {from, to}, answer in +24 -> +52
#include "tod_hud.h"
#include "hardware_input.h"
#include "recomp_profile.h"
#include "recomp_runtime.h"
#include "win32_abi.h"

#include <android/log.h>
#include <math.h>

#define LOGI(...) recomp_android_log(ANDROID_LOG_INFO, "tod-aim", __VA_ARGS__)

enum { GLOBALS = 0xA3B58C, GLOBALS2 = 0xA3B590, SCRIPT_NODE = 0xA3B75C,
       LIST_TYPE = 0xA3B8A8, LISTS_TYPE = 0xA3BAD0 };
enum { FN_FIELD = 0x869E80, FN_FIELD_BY_ID = 0x86A6A0, FN_METHOD = 0x869E60,
       FN_WORLD_MATRIX = 0x4842C0 };

#define CROSS_X (0.15f / 5.5f)
#define CROSS_Y (0.66f / 5.5f)
#define DEG 0.01745329f

static uint32_t rd(uint32_t p, uint32_t offset) { return p >= 0x10000u ? recomp_read32(p + offset) : 0; }

static uint32_t call(Cpu *cpu, uint32_t fn, uint32_t self, unsigned argc, uint32_t a, uint32_t b) {
    const uint32_t args[2] = { a, b };
    cpu->ecx = self;
    return recomp_call_guest(cpu, fn, argc, args);
}

static uint32_t field(Cpu *cpu, uint32_t fn, uint32_t node, uint32_t index, uint32_t scratch) {
    if (node < 0x10000u) return 0;
    recomp_write32(scratch, 0);
    call(cpu, fn, node, 2, index, scratch);
    return recomp_read32(scratch);
}

static bool matrix(Cpu *cpu, uint32_t node, uint32_t scratch, float m[16]) {
    if (!rd(node, 60)) return false;
    call(cpu, FN_WORLD_MATRIX, node, 1, scratch, 0);
    for (unsigned i = 0; i < 16; ++i) {
        m[i] = recomp_read_f32(scratch + 4 * i);
        if (!isfinite(m[i])) return false;
    }
    return true;
}

static bool sees(Cpu *cpu, uint32_t player, uint32_t entry, uint32_t scratch) {
    uint32_t sight = rd(rd(rd(GLOBALS, 0), 24), 636);
    if (!rd(sight, 24)) return true;
    recomp_write32(scratch, player);
    recomp_write32(scratch + 4, entry);
    call(cpu, FN_METHOD, sight, 2, (uint32_t)-6, scratch);
    return rd(rd(sight, 24), 52) != 0;
}

// How far one mouse count turns the view depends on the frame time, the game's
// sensitivity setting and its invert option, so it is measured from every look
// movement, the player's own included. Both sides go through the same leaky sum,
// which hides the frame or two between a movement and its effect.
typedef struct { float moved, turned, mm, mt, carry, prior; } Axis;

static void measure(Axis *a, float counts, float turn) {
    a->moved = a->moved * 0.9f + counts;
    a->turned = a->turned * 0.9f + turn;
    if (fabsf(a->moved) < 1) return;
    a->mm = a->mm * 0.98f + a->moved * a->moved;
    a->mt = a->mt * 0.98f + a->moved * a->turned;
}

static float per_count(const Axis *a) {
    float turn = (a->mt + a->prior * 500.0f) / (a->mm + 500.0f);
    return fabsf(turn) >= 0.0002f ? turn : copysignf(0.0002f, turn);
}

static int steer(Axis *a, float error, float dead) {
    float counts = fabsf(error) > dead ? 0.15f * error / per_count(a) : 0;
    float most = a->mm > 6000 ? 40 : 2 + a->mm / 200;   // Small steps until measured.
    counts = counts > most ? most : counts < -most ? -most : counts;
    a->carry = counts != 0 ? a->carry + counts : 0;
    int whole = (int)a->carry;
    a->carry -= (float)whole;
    return whole;
}

static uint32_t locked;             // Compared only, never followed.

static void assist(Cpu *cpu, bool firing, uint32_t frame) {
    static Axis yaw = { .prior = 0.002f }, pitch = { .prior = -0.002f };
    static uint32_t last_frame, hidden[8], hidden_at[8], sight_at;
    static float ahead[3];
    static int32_t seen_x, seen_y;

    const uint32_t scratch = cpu->esp - 96u;
    cpu->esp = scratch - 16u;
    uint32_t globals = rd(rd(GLOBALS, 0), 24);
    float eye[16];
    int32_t total_x, total_y;
    recomp_hardware_mouse_total(&total_x, &total_y);
    if (!matrix(cpu, rd(globals, 608), scratch, eye)) return;
    if (frame - last_frame == 1) {
        float x = ahead[0] * eye[0] + ahead[1] * eye[1] + ahead[2] * eye[2];
        float y = ahead[0] * eye[4] + ahead[1] * eye[5] + ahead[2] * eye[6];
        float z = ahead[0] * eye[8] + ahead[1] * eye[9] + ahead[2] * eye[10];
        if (z > 0.8f) {              // Otherwise the camera cut to another view.
            measure(&yaw, (float)(total_x - seen_x), -atan2f(x, z));
            measure(&pitch, (float)(total_y - seen_y), -atan2f(y, z));
        }
    } else yaw.moved = yaw.turned = pitch.moved = pitch.turned = 0;
    last_frame = frame;
    seen_x = total_x;
    seen_y = total_y;
    for (unsigned i = 0; i < 3; ++i) ahead[i] = eye[8 + i];
    if (!firing) { locked = 0; return; }

    uint32_t player = rd(rd(rd(GLOBALS2, 0), 24), 132);
    uint32_t lists = rd(rd(rd(globals, 620), 24), 12);
    uint32_t list_stride = rd(rd(LIST_TYPE, 0), 36), lists_stride = rd(rd(LISTS_TYPE, 0), 36);
    if (!player || !lists || !list_stride || !lists_stride) {
        if (frame % 60 == 0) LOGI("no target list: player %08x lists %08x (frame %u)", player, lists, frame);
        return;
    }
    uint32_t faction = field(cpu, FN_FIELD, player, 0, scratch)
        ? field(cpu, FN_FIELD_BY_ID, player, 680, scratch) : rd(rd(player, 24), 24);
    if (faction * lists_stride >= rd(lists, 8)) return;
    uint32_t list = rd(rd(rd(lists, 4), 4), 4 * faction * lists_stride);
    uint32_t count = rd(list, 8) / list_stride, data = rd(rd(list, 4), 4);
    if (!data) return;
    if (count > 64) count = 64;

    typedef struct { uint32_t entry; float ex, ey, score; } Pick;
    Pick best[3];
    unsigned found = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t entry = recomp_read32(data + 4 * i * list_stride);
        if (entry < 0x10000u || entry == player) continue;
        uint32_t blind = hidden_at[(entry >> 4) % 8];
        if (hidden[(entry >> 4) % 8] == entry && frame - blind < 20) continue;
        uint32_t node = field(cpu, FN_FIELD, field(cpu, FN_FIELD, entry, 6, scratch), 4, scratch);
        float at[16];
        if (!matrix(cpu, node, scratch, at)) continue;
        float d[3] = { at[12] - eye[12], at[13] - eye[13], at[14] - eye[14] };
        float x = d[0] * eye[0] + d[1] * eye[1] + d[2] * eye[2];
        float y = d[0] * eye[4] + d[1] * eye[5] + d[2] * eye[6];
        float z = d[0] * eye[8] + d[1] * eye[9] + d[2] * eye[10];
        if (z < 1.0f || z > 60.0f) continue;
        Pick p = { entry, atan2f(x, z) - atanf(CROSS_X), atan2f(y, z) - atanf(CROSS_Y), 0 };
        float reach = entry == locked ? 35 * DEG : 25 * DEG;
        if (fabsf(p.ex) > reach || fabsf(p.ey) > reach) continue;
        p.score = hypotf(p.ex, p.ey) + z * 0.3f * DEG - (entry == locked ? 8 * DEG : 0);
        unsigned slot = found < 3 ? found++ : 3;
        while (slot > 0 && best[slot - 1].score > p.score) {
            if (slot < 3) best[slot] = best[slot - 1];
            --slot;
        }
        if (slot < 3) best[slot] = p;
    }
    const Pick *target = NULL;
    for (unsigned i = 0; i < found && !target; ++i) {
        bool recheck = best[i].entry != locked || frame - sight_at >= 10;
        if (!recheck || sees(cpu, player, best[i].entry, scratch)) {
            if (recheck) sight_at = frame;
            target = &best[i];
        } else {
            unsigned h = (best[i].entry >> 4) % 8;
            hidden[h] = best[i].entry;
            hidden_at[h] = frame;
        }
    }
    if (!target) {
        if (locked || frame % 60 == 0)
            LOGI("no target: %u listed for faction %u, %u in view but hidden (frame %u)", count, faction, found, frame);
        locked = 0;
        return;
    }
    if (target->entry != locked)
        LOGI("aim at %08x: %.1f, %.1f degrees off, %u of %u in view (frame %u)", target->entry,
             target->ex / DEG, target->ey / DEG, found, count, frame);
    locked = target->entry;
    int dx = steer(&yaw, target->ex, 0.5f * DEG);
    int dy = steer(&pitch, target->ey, 0.7f * DEG);
    if (dx || dy) recomp_hardware_mouse_move(dx, dy, 0, 0);
    if (frame % 60 == 0)
        LOGI("holding %08x: %.1f, %.1f degrees off, sent %d,%d, turn per count %.5f, %.5f", locked,
             target->ex / DEG, target->ey / DEG, dx, dy, per_count(&yaw), per_count(&pitch));
}

void tod_aim_frame(Cpu *cpu, bool firing, uint32_t frame) {
    const uint32_t regs[8] = { cpu->eax, cpu->ecx, cpu->edx, cpu->ebx, cpu->esp, cpu->ebp, cpu->esi, cpu->edi };
    uint32_t script[3];
    for (unsigned i = 0; i < 3; ++i) script[i] = recomp_read32(SCRIPT_NODE + 4 * i);
    assist(cpu, firing, frame);
    for (unsigned i = 0; i < 3; ++i) recomp_write32(SCRIPT_NODE + 4 * i, script[i]);
    cpu->eax = regs[0]; cpu->ecx = regs[1]; cpu->edx = regs[2]; cpu->ebx = regs[3];
    cpu->esp = regs[4]; cpu->ebp = regs[5]; cpu->esi = regs[6]; cpu->edi = regs[7];
}
