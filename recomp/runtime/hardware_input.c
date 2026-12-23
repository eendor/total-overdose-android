#include "hardware_input.h"

#include <pthread.h>
#include <string.h>

typedef struct {
    RecompInputEvent events[RECOMP_INPUT_BUFFER_SIZE];
    unsigned first, count;
} InputQueue;

static pthread_mutex_t input_lock = PTHREAD_MUTEX_INITIALIZER;
static InputQueue key_queue, mouse_queue;
static int32_t mouse_axes[3];
static uint8_t mouse_buttons[8];
static uint8_t keys[256], delivered_keys[256];
static uint32_t sequence;

static void enqueue(InputQueue *queue, uint32_t offset, uint32_t value, uint32_t time_ms) {
    unsigned slot = (queue->first + queue->count) % RECOMP_INPUT_BUFFER_SIZE;
    queue->events[slot] = (RecompInputEvent){offset, value, time_ms, sequence++};
    ++queue->count;
}

// Discard stale history on overflow or focus loss, but synchronize the
// guest with the held state so a dropped key-up can never stick.
static void sync_keys(uint32_t time_ms) {
    key_queue.first = key_queue.count = 0;
    for (unsigned i = 1; i < sizeof(keys); ++i)
        if (keys[i] != delivered_keys[i]) enqueue(&key_queue, i, keys[i], time_ms);
}

void recomp_hardware_key(unsigned dik, bool down, uint32_t time_ms) {
    if (!dik || dik >= sizeof(keys)) return;
    pthread_mutex_lock(&input_lock);
    uint8_t value = down ? 0x80 : 0;
    if (keys[dik] != value) {
        keys[dik] = value;
        if (key_queue.count == RECOMP_INPUT_BUFFER_SIZE) sync_keys(time_ms);
        else enqueue(&key_queue, dik, value, time_ms);
    }
    pthread_mutex_unlock(&input_lock);
}

// DIMOFS_X, _Y, _Z are 0, 4, 8; buttons follow at 12. The game drains this
// buffer every frame, so on overflow only the oldest motion is lost; button
// changes are kept by replacing motion records first.
static void mouse_event(uint32_t offset, uint32_t value, uint32_t time_ms) {
    if (mouse_queue.count == RECOMP_INPUT_BUFFER_SIZE) {
        if (offset < 12) return;
        mouse_queue.first = (mouse_queue.first + 1) % RECOMP_INPUT_BUFFER_SIZE;
        --mouse_queue.count;
    }
    enqueue(&mouse_queue, offset, value, time_ms);
}

static uint32_t mouse_total[2];

void recomp_hardware_mouse_total(int32_t *x, int32_t *y) {
    pthread_mutex_lock(&input_lock);
    *x = (int32_t)mouse_total[0];
    *y = (int32_t)mouse_total[1];
    pthread_mutex_unlock(&input_lock);
}

void recomp_hardware_mouse_move(int32_t dx, int32_t dy, int32_t wheel, uint32_t time_ms) {
    const int32_t motion[3] = {dx, dy, wheel};
    pthread_mutex_lock(&input_lock);
    mouse_total[0] += (uint32_t)dx;
    mouse_total[1] += (uint32_t)dy;
    for (unsigned i = 0; i < 3; ++i) {
        if (!motion[i]) continue;
        mouse_axes[i] += motion[i];
        mouse_event(4 * i, (uint32_t)motion[i], time_ms);
    }
    pthread_mutex_unlock(&input_lock);
}

void recomp_hardware_mouse_button(unsigned button, bool down, uint32_t time_ms) {
    if (button >= sizeof(mouse_buttons)) return;
    pthread_mutex_lock(&input_lock);
    uint8_t value = down ? 0x80 : 0;
    if (mouse_buttons[button] != value) {
        mouse_buttons[button] = value;
        mouse_event(12 + button, value, time_ms);
    }
    pthread_mutex_unlock(&input_lock);
}

void recomp_hardware_mouse_state(void *state, unsigned size) {
    pthread_mutex_lock(&input_lock);
    memset(state, 0, size);
    if (size >= 16) {
        memcpy(state, mouse_axes, sizeof(mouse_axes));
        unsigned buttons = size - 12;
        memcpy((uint8_t *)state + 12, mouse_buttons, buttons < 8 ? buttons : 8);
        memset(mouse_axes, 0, sizeof(mouse_axes));
    }
    pthread_mutex_unlock(&input_lock);
}

void recomp_hardware_reset(void) {
    pthread_mutex_lock(&input_lock);
    for (unsigned i = 0; i < sizeof(mouse_buttons); ++i)
        if (mouse_buttons[i]) { mouse_buttons[i] = 0; mouse_event(12 + i, 0, 0); }
    memset(mouse_axes, 0, sizeof(mouse_axes));
    memset(keys, 0, sizeof(keys));
    sync_keys(0);
    pthread_mutex_unlock(&input_lock);
}

unsigned recomp_hardware_read(unsigned kind, unsigned count, bool peek, void *records, unsigned stride) {
    // DWORD dwOfs, dwData, dwTimeStamp, dwSequence; DX8 adds a 32-bit uAppData.
    if (stride != 16 && stride != 20) return 0;
    pthread_mutex_lock(&input_lock);
    InputQueue *queue = kind == RECOMP_INPUT_KEYBOARD ? &key_queue : &mouse_queue;
    if (count > queue->count) count = queue->count;
    for (unsigned i = 0; i < count; ++i) {
        RecompInputEvent event = queue->events[(queue->first + i) % RECOMP_INPUT_BUFFER_SIZE];
        if (records) {
            uint32_t values[] = {event.offset, event.value, event.time_ms, event.sequence, UINT32_MAX};
            memcpy((uint8_t *)records + i * stride, values, stride);
            if (!peek && queue == &key_queue) delivered_keys[event.offset] = (uint8_t)event.value;
        }
    }
    if (!peek) {
        queue->first = (queue->first + count) % RECOMP_INPUT_BUFFER_SIZE;
        queue->count -= count;
    }
    pthread_mutex_unlock(&input_lock);
    return count;
}

void recomp_hardware_keyboard_state(uint8_t state[256]) {
    pthread_mutex_lock(&input_lock);
    memcpy(state, keys, sizeof(keys));
    pthread_mutex_unlock(&input_lock);
}
