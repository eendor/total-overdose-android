// Audio device for the harness: consumes PCM at 44.1 kHz and measures its level.
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <time.h>

const SLInterfaceID SL_IID_ANDROIDSIMPLEBUFFERQUEUE = "queue", SL_IID_ENGINE = "engine", SL_IID_PLAY = "play";
_Atomic unsigned long harness_audio_frames, harness_audio_loud;
static _Atomic unsigned queued;
static _Atomic bool playing, running;
static slAndroidSimpleBufferQueueCallback callback;
static void *callback_arg;
static pthread_t thread;

static SLresult ok(SLObjectItf o, SLboolean async) { (void)o; (void)async; return SL_RESULT_SUCCESS; }
static SLresult enqueue(SLAndroidSimpleBufferQueueItf q, const void *data, SLuint32 size) {
    (void)q;
    const int16_t *pcm = data;
    unsigned loud = 0;
    for (SLuint32 i = 0; i < size / 2; ++i) loud += pcm[i] > 64 || pcm[i] < -64;
    atomic_fetch_add(&harness_audio_frames, size / 4);
    atomic_fetch_add(&harness_audio_loud, loud);
    atomic_fetch_add(&queued, 1);
    return SL_RESULT_SUCCESS;
}
static SLresult on_empty(SLAndroidSimpleBufferQueueItf q, slAndroidSimpleBufferQueueCallback fn, void *arg) {
    (void)q; callback = fn; callback_arg = arg; return SL_RESULT_SUCCESS;
}
static SLresult get_state(SLAndroidSimpleBufferQueueItf q, SLAndroidSimpleBufferQueueState *s) {
    (void)q; s->count = atomic_load(&queued); s->index = 0; return SL_RESULT_SUCCESS;
}
static SLresult set_state(SLPlayItf p, SLuint32 state) { (void)p; atomic_store(&playing, state == SL_PLAYSTATE_PLAYING); return SL_RESULT_SUCCESS; }
static const struct SLAndroidSimpleBufferQueueItf_ queue_methods = {enqueue, on_empty, get_state}, *const queue = &queue_methods;
static const struct SLPlayItf_ play_methods = {set_state}, *const play = &play_methods;

static void *device(void *unused) {
    (void)unused;
    struct timespec tick = {0, 17414966};   // bursts of 3 x 256 frames, like a phone
    while (atomic_load(&running)) {
        nanosleep(&tick, NULL);
        if (!atomic_load(&playing) || !atomic_load(&queued)) continue;
        for (int i = 0; i < 3 && atomic_load(&queued); ++i) {
            atomic_fetch_sub(&queued, 1);
            if (callback) callback(&queue, callback_arg);
        }
    }
    return NULL;
}
static SLresult player_realize(SLObjectItf o, SLboolean async) {
    (void)o; (void)async;
    atomic_store(&running, true);
    return pthread_create(&thread, NULL, device, NULL) ? 1 : SL_RESULT_SUCCESS;
}
static void nothing(SLObjectItf o) { (void)o; }
static void player_destroy(SLObjectItf o) { (void)o; atomic_store(&running, false); pthread_join(thread, NULL); }
static SLresult mix(SLEngineItf e, SLObjectItf *out, SLuint32 n, const SLInterfaceID *i, const SLboolean *r);
static SLresult make_player(SLEngineItf e, SLObjectItf *out, SLDataSource *s, SLDataSink *k, SLuint32 n,
                            const SLInterfaceID *i, const SLboolean *r);
static const struct SLEngineItf_ engine_methods = {mix, make_player}, *const engine = &engine_methods;
static SLresult get(SLObjectItf o, SLInterfaceID id, void *out) {
    (void)o;
    *(const void **)out = id == SL_IID_ENGINE ? (const void *)&engine : id == SL_IID_PLAY ? (const void *)&play : (const void *)&queue;
    return SL_RESULT_SUCCESS;
}
static const struct SLObjectItf_ object_methods = {ok, get, nothing}, *const object = &object_methods;
static const struct SLObjectItf_ player_methods = {player_realize, get, player_destroy}, *const player = &player_methods;
static SLresult mix(SLEngineItf e, SLObjectItf *out, SLuint32 n, const SLInterfaceID *i, const SLboolean *r) {
    (void)e; (void)n; (void)i; (void)r; *out = &object; return SL_RESULT_SUCCESS;
}
static SLresult make_player(SLEngineItf e, SLObjectItf *out, SLDataSource *s, SLDataSink *k, SLuint32 n,
                            const SLInterfaceID *i, const SLboolean *r) {
    (void)e; (void)s; (void)k; (void)n; (void)i; (void)r; *out = &player; return SL_RESULT_SUCCESS;
}
SLresult slCreateEngine(SLObjectItf *out, SLuint32 n, const void *o, SLuint32 c, const SLInterfaceID *i, const SLboolean *r) {
    (void)n; (void)o; (void)c; (void)i; (void)r; *out = &object; return SL_RESULT_SUCCESS;
}
