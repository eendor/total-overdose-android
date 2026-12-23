#ifndef RECOMP_HARDWARE_INPUT_H
#define RECOMP_HARDWARE_INPUT_H

#include <stdbool.h>
#include <stdint.h>

enum { RECOMP_INPUT_MOUSE = 1, RECOMP_INPUT_KEYBOARD = 2 };
enum { RECOMP_INPUT_BUFFER_SIZE = 512 };

typedef struct {
    uint32_t offset, value, time_ms, sequence;
} RecompInputEvent;

// Android UI thread. Nothing here calls guest code or writes guest memory.
void recomp_hardware_key(unsigned dik, bool down, uint32_t time_ms);
void recomp_hardware_reset(void);
// Relative motion in guest pixels, wheel in notches of 120, buttons 0-7.
void recomp_hardware_mouse_move(int32_t dx, int32_t dy, int32_t wheel, uint32_t time_ms);
// Everything sent through recomp_hardware_mouse_move so far, wrapping.
void recomp_hardware_mouse_total(int32_t *x, int32_t *y);
void recomp_hardware_mouse_button(unsigned button, bool down, uint32_t time_ms);

// Guest DirectInput polling. A NULL result drains (or counts with peek) events.
unsigned recomp_hardware_read(unsigned kind, unsigned count, bool peek, void *records, unsigned stride);
void recomp_hardware_keyboard_state(uint8_t keys[256]);
// DIMOUSESTATE/DIMOUSESTATE2: axis motion since the previous call, then buttons.
void recomp_hardware_mouse_state(void *state, unsigned size);

#endif
