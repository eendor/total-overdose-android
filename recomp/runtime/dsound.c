// The guest owns the stream refill, voices and sequencing. DirectSound's
// buffers are mixed here into a single Android PCM output.
#include "android_perfhint.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>
#include "com.h"
#include "recomp_runtime.h"
#include "win32_audio.h"

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <android/log.h>
#include "recomp_profile.h"
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define DS_INVALIDPARAM       0x80070057u
#define DS_UNSUPPORTED        0x80004001u
#define DS_CONTROLUNAVAIL     0x8878001eu
#define DS_INVALIDCALL        0x88780032u
#define DS_PRIOLEVELNEEDED    0x88780046u
#define DS_BADFORMAT          0x88780064u
#define DS_NODRIVER           0x88780078u
#define DS_ALREADYINITIALIZED 0x88780082u
#define DS_PRIMARY            0x00000001u
#define DS_CTRL3D             0x00000010u
#define DS_CTRLFREQUENCY      0x00000020u
#define DS_CTRLPAN            0x00000040u
#define DS_CTRLVOLUME         0x00000080u
#define DS_MUTEATMAX          0x00020000u
#define DS_LOOPING            0x00000001u
#define DS_STATUS_LOOPING     0x00000004u
#define DS_LOCK_FROM_CURSOR   0x00000001u
#define DS_LOCK_ENTIRE        0x00000002u
#define DS3D_DEFERRED         1u
#define DS3D_HEADRELATIVE     1u
#define DS3D_DISABLE          2u

#define MIX_RATE    44100u
#define MIX_FRAMES   256u
#define MIX_BUFFERS   12u   // queue capacity
#define MIX_TARGET     8u   // average fill, 46 ms
#define MIX_MAX_VOICES 32u

typedef struct { float x, y, z; } Vector;

typedef struct {
    uint32_t size;
    Vector position, velocity, front, top;
    float distance_factor, rolloff, doppler;
} Listener;

typedef struct {
    uint32_t size;
    Vector position, velocity;
    uint32_t inside, outside;
    Vector cone;
    int32_t outside_volume;
    float min_distance, max_distance;
    uint32_t mode;
} Spatial;

_Static_assert(sizeof(Listener) == 64 && sizeof(Spatial) == 64, "DirectSound3D guest ABI");

typedef struct {
    Listener listener, pending;
    uint32_t level, primary;
    bool any_spatial_dirty;
} Sound;

#define STALE_BLOCK  1024u  // bytes
#define STALE_BLOCKS  256u

typedef struct SoundBuffer {
    struct SoundBuffer *next;
    Sound *sound;
    uint32_t self, root, view, flags, bytes, memory;
    WaveFormat format;
    // The locked memory itself, as with a Windows software buffer. DieselPower
    // (10008afc) keeps the buffer locked and unlocks it only to lock it again
    // before the next refill, so a copy made by Unlock is one refill late.
    uint8_t *samples;
    uint32_t block, blocks, stale, passed[STALE_BLOCKS];   // see watch_refill
    uint32_t frequency, first, first_size, second_size;
    int32_t volume, pan;
    double position;              // source frames, fractional when resampling
    bool playing, looping, locked, spatial_dirty;
    Spatial spatial, pending;
} SoundBuffer;

static ComClass sound_class, buffer_class, listener_class, spatial_class;
static SoundBuffer *buffers;
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;

static SLObjectItf engine, output_mix, player;
static SLAndroidSimpleBufferQueueItf audio_queue;
static int16_t output[MIX_BUFFERS + 1][MIX_FRAMES * 2];
static unsigned next_output;
static bool reported_samples;
static _Atomic int mix_peak;
static SLPlayItf player_play;
static bool sound_paused;

static float limitf(float value, float lower, float upper) {
    return fminf(fmaxf(value, lower), upper);
}

static float dot(Vector a, Vector b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static Vector minus(Vector a, Vector b) {
    return (Vector){ a.x - b.x, a.y - b.y, a.z - b.z };
}
static Vector cross(Vector a, Vector b) {
    return (Vector){ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
static Vector normalized(Vector a, float length) {
    return length > 0 ? (Vector){ a.x / length, a.y / length, a.z / length } : (Vector){0};
}
static float volume_gain(float db100) {
    if (db100 <= -10000.0f) return 0.0f;
    if (db100 >= 0.0f) return 1.0f;
    // 10^(db100 / 2000) == 2^(db100 * log2(10) / 2000), ~8x faster than powf.
    return exp2f(db100 * 0.0016609640474436812f);
}

static float spatial_gain(const SoundBuffer *b, Vector listener_right, float *pan, float *pitch) {
    const Spatial *s = &b->spatial;
    const Listener *l = &b->sound->listener;
    bool relative = s->mode == DS3D_HEADRELATIVE;
    Vector offset = relative ? s->position : minus(s->position, l->position);
    float dist_sq = dot(offset, offset);
    if ((b->flags & DS_MUTEATMAX) && dist_sq >= s->max_distance * s->max_distance) return 0.0f;
    if (!(dist_sq > 0.0f)) return 1.0f;
    float distance = sqrtf(dist_sq);
    float inv_dist = 1.0f / distance;
    Vector direction = { offset.x * inv_dist, offset.y * inv_dist, offset.z * inv_dist };
    Vector right = relative ? (Vector){1, 0, 0} : listener_right;
    *pan = limitf(dot(direction, right), -1, 1);

    Vector ear_velocity = relative ? (Vector){0} : l->velocity;
    float factor = l->distance_factor * l->doppler;
    if (factor != 0.0f) {
        float ear = limitf(dot(ear_velocity, direction) * factor, -171.5f, 171.5f);
        float source = limitf(dot(s->velocity, direction) * factor, -171.5f, 171.5f);
        *pitch = (343.0f + ear) / (343.0f + source);
    }
    float distance_used = limitf(distance, s->min_distance, s->max_distance);
    float gain = s->min_distance / (s->min_distance + l->rolloff * (distance_used - s->min_distance));
    if (s->inside < 360) {
        float cone_sq = dot(s->cone, s->cone);
        if (cone_sq > 0.0f) {
            float cos_angle = limitf(-dot(s->cone, direction) / sqrtf(cone_sq), -1, 1);
            float angle = acosf(cos_angle) * (180.0f / 3.14159265f);
            float inside = s->inside * 0.5f, outside = s->outside * 0.5f;
            if (angle > inside) {
                float amount = outside > inside ? fminf((angle - inside) / (outside - inside), 1) : 1;
                gain *= volume_gain(amount * s->outside_volume);
            }
        }
    }
    return gain;
}

static int channel_sample(const SoundBuffer *b, uint32_t frame, unsigned channel) {
    const uint8_t *sample = b->samples + frame * b->format.alignment;
    if (b->format.bits == 8) return ((int)sample[channel] - 128) * 256;
    sample += 2 * channel;
    return (int16_t)(sample[0] | (sample[1] << 8));
}

static inline void advance_voice_silent(SoundBuffer *b, uint32_t frames, double step) {
    double position = b->position + step * MIX_FRAMES;
    if (position >= frames) {
        if (!b->looping) { b->playing = false; position = 0; }
        else position = fmod(position, frames);
    }
    b->position = position;
}

typedef struct {
    SoundBuffer *b;
    uint32_t frames;
    float left, right, score;
    double step;
} ActiveVoice;

// Diagnostics: a streamed buffer must hold new sound each time the cursor comes
// round. Counts the blocks that still held what was played on the last pass.
static void watch_refill(SoundBuffer *b) {
    uint32_t count = b->bytes / STALE_BLOCK;
    if (!b->looping || count < 2 || count > STALE_BLOCKS) return;
    uint32_t now = (uint32_t)b->position * b->format.alignment / STALE_BLOCK;
    if (now >= count) now = count - 1;   // the partial block at the end
    for (unsigned guard = 0; b->block != now && guard < 8; ++guard) {
        uint32_t k = b->block < count ? b->block : 0, hash = 2166136261u, words[STALE_BLOCK / 4], any = 0;
        memcpy(words, b->samples + k * STALE_BLOCK, sizeof(words));
        for (unsigned i = 0; i < STALE_BLOCK / 4; ++i) { hash = (hash ^ words[i]) * 16777619u; any |= words[i]; }
        ++b->blocks;
        b->stale += any && hash == b->passed[k];
        b->passed[k] = hash;
        b->block = (k + 1) % count;
    }
    b->block = now;
}

// Called with audio_lock. This is also the clock for the DirectSound cursors;
// it is driven by completed output buffers, independent of the guest timers.
static void mix_output(int16_t *out) {
    float mixed[MIX_FRAMES * 2] = {0};
    ActiveVoice top[MIX_MAX_VOICES];
    unsigned top_count = 0;
    unsigned min_idx = 0;
    float min_score = 0.0f;
    Sound *cached_sound = NULL;
    Vector cached_right = {1, 0, 0};

    for (SoundBuffer *b = buffers; b; b = b->next) {
        if (!b->playing || !b->samples) continue;
        uint32_t frames = b->bytes / b->format.alignment;
        float gain = volume_gain((float)b->volume), pitch = 1.0f;
        float left = volume_gain(-fmaxf(0.0f, (float)b->pan));
        float right = volume_gain(fminf(0.0f, (float)b->pan));
        if ((b->flags & DS_CTRL3D) && b->spatial.mode != DS3D_DISABLE) {
            if (b->sound != cached_sound) {
                cached_sound = b->sound;
                const Listener *l = &cached_sound->listener;
                Vector r = cross(l->top, l->front);
                cached_right = normalized(r, sqrtf(dot(r, r)));
            }
            float pan = 0.0f;
            gain *= spatial_gain(b, cached_right, &pan, &pitch);
            left *= sqrtf(1.0f - fmaxf(0.0f, pan));
            right *= sqrtf(1.0f + fminf(0.0f, pan));
        }
        left *= gain;
        right *= gain;
        double step = (double)b->frequency * pitch / MIX_RATE;
        float score = fmaxf(left, right);
        if (score < 1e-4f) {
            advance_voice_silent(b, frames, step);
            continue;
        }
        // Keep the 32 loudest audible voices during massive 8-clan clashes;
        // advance quieter excess voices in O(1) so cursors and GetStatus match.
        if (top_count < MIX_MAX_VOICES) {
            top[top_count] = (ActiveVoice){ b, frames, left, right, score, step };
            if (top_count == 0 || score < min_score) {
                min_score = score;
                min_idx = top_count;
            }
            ++top_count;
        } else if (score > min_score) {
            advance_voice_silent(top[min_idx].b, top[min_idx].frames, top[min_idx].step);
            top[min_idx] = (ActiveVoice){ b, frames, left, right, score, step };
            min_idx = 0;
            min_score = top[0].score;
            for (unsigned k = 1; k < MIX_MAX_VOICES; ++k) {
                if (top[k].score < min_score) {
                    min_score = top[k].score;
                    min_idx = k;
                }
            }
        } else {
            advance_voice_silent(b, frames, step);
        }
    }

    for (unsigned v = 0; v < top_count; ++v) {
        SoundBuffer *b = top[v].b;
        uint32_t frames = top[v].frames;
        float left = top[v].left, right = top[v].right;
        double step = top[v].step;
        double position = b->position;
        if (b->format.bits == 16 && frames > 1 && position + step * MIX_FRAMES < (double)(frames - 1)) {
            const int16_t *pcm = (const int16_t *)b->samples;
            if (step == 1.0 && position == (double)(uint32_t)position) {
                uint32_t at = (uint32_t)position;
                if (b->format.channels == 1) {
                    const int16_t *src = pcm + at;
                    for (unsigned i = 0; i < MIX_FRAMES; ++i) {
                        float s = (float)src[i];
                        mixed[2 * i]     += s * left;
                        mixed[2 * i + 1] += s * right;
                    }
                } else {
                    const int16_t *src = pcm + at * 2u;
                    for (unsigned i = 0; i < MIX_FRAMES; ++i) {
                        mixed[2 * i]     += (float)src[2 * i] * left;
                        mixed[2 * i + 1] += (float)src[2 * i + 1] * right;
                    }
                }
                b->position = (double)(at + MIX_FRAMES);
                continue;
            }
            uint64_t pos_fp = (uint64_t)(position * 4294967296.0);
            uint64_t step_fp = (uint64_t)(step * 4294967296.0);
            const float inv_frac = 1.0f / 65536.0f;
            if (b->format.channels == 1) {
                for (unsigned i = 0; i < MIX_FRAMES; ++i) {
                    uint32_t at = (uint32_t)(pos_fp >> 32);
                    float frac = (float)((uint32_t)(pos_fp >> 16) & 0xFFFFu) * inv_frac;
                    float s = (float)pcm[at] + frac * (float)(pcm[at + 1] - pcm[at]);
                    mixed[2 * i]     += s * left;
                    mixed[2 * i + 1] += s * right;
                    pos_fp += step_fp;
                }
            } else {
                for (unsigned i = 0; i < MIX_FRAMES; ++i) {
                    uint32_t at = (uint32_t)(pos_fp >> 32);
                    float frac = (float)((uint32_t)(pos_fp >> 16) & 0xFFFFu) * inv_frac;
                    const int16_t *p0 = pcm + at * 2u;
                    float sl = (float)p0[0] + frac * (float)(p0[2] - p0[0]);
                    float sr = (float)p0[1] + frac * (float)(p0[3] - p0[1]);
                    mixed[2 * i]     += sl * left;
                    mixed[2 * i + 1] += sr * right;
                    pos_fp += step_fp;
                }
            }
            b->position = (double)pos_fp / 4294967296.0;
            continue;
        }
        unsigned right_channel = b->format.channels - 1;
        for (unsigned i = 0; i < MIX_FRAMES; ++i) {
            if (position >= frames) {
                if (!b->looping) { b->playing = false; position = 0; break; }
                position = fmod(position, frames);
            }
            uint32_t at = (uint32_t)position, next = at + 1;
            if (next == frames) next = b->looping ? 0 : at;
            float fraction = (float)(position - at);
            int a = channel_sample(b, at, 0), z = channel_sample(b, next, 0);
            mixed[2 * i] += (a + fraction * (z - a)) * left;
            a = channel_sample(b, at, right_channel); z = channel_sample(b, next, right_channel);
            mixed[2 * i + 1] += (a + fraction * (z - a)) * right;
            position += step;
        }
        if (position >= frames) {
            if (!b->looping) b->playing = false;
            position = b->looping ? fmod(position, frames) : 0;
        }
        b->position = position;
    }
    for (unsigned v = 0; v < top_count; ++v) watch_refill(top[v].b);

    // Loud scenes add up past 16 bits. Turn the whole mix down for a moment
    // instead of cutting the tops off, which crackles.
    static float level = 1.0f;
    float loudest = 0;
    for (unsigned i = 0; i < MIX_FRAMES * 2; ++i) loudest = fmaxf(loudest, fabsf(mixed[i]));
    float wanted = fminf(loudest > 32000.0f ? 32000.0f / loudest : 1.0f, level + 0.01f);
    float slope = (wanted - level) / MIX_FRAMES;
    for (unsigned i = 0; i < MIX_FRAMES; ++i) {
        level += slope;
        mixed[2 * i] *= level;
        mixed[2 * i + 1] *= level;
    }
    level = wanted;
    bool nonzero = false;
    int peak = 0;
    for (unsigned i = 0; i < MIX_FRAMES * 2; ++i) {
        out[i] = (int16_t)limitf(mixed[i], INT16_MIN, INT16_MAX);
        nonzero |= out[i] != 0;
        if (abs(out[i]) > peak) peak = abs(out[i]);
    }
    if (peak > atomic_load(&mix_peak)) atomic_store(&mix_peak, peak);
    if (nonzero && !reported_samples) {
        reported_samples = true;
        recomp_android_log(ANDROID_LOG_INFO, "recomp", "DirectSound: first non-silent mix");
    }
}

// Android empties the queue in uneven bursts. Streaming code in the game follows
// the play cursor with little slack, so the cursor must advance evenly: a thread
// mixes on a steady clock and the queue absorbs the bursts. The clock is trimmed
// by the average queue level, which locks it to the real output rate.
static pthread_t mixer_thread;
static _Atomic bool mixer_running;

static void *mixer_main(void *unused) {
    (void)unused;
    recomp_cpu_allow_all();
    setpriority(PRIO_PROCESS, 0, -16);   // Process.THREAD_PRIORITY_AUDIO
    const double period = 1e9 * MIX_FRAMES / MIX_RATE;
    double level = MIX_TARGET;
    unsigned empty = 0, late = 0, ticks = 0;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t next = now.tv_sec * 1000000000LL + now.tv_nsec;
    while (atomic_load(&mixer_running)) {
        pthread_mutex_lock(&audio_lock);
        SLAndroidSimpleBufferQueueState state = {0};
        if (audio_queue && !sound_paused && (*audio_queue)->GetState(audio_queue, &state) == SL_RESULT_SUCCESS) {
            empty += state.count == 0;
            // One buffer per tick; a second one only to escape an underrun.
            for (unsigned n = state.count < 2 ? 2 : 1; n && state.count < MIX_BUFFERS; --n, ++state.count) {
                int16_t *samples = output[next_output++ % (MIX_BUFFERS + 1)];
                mix_output(samples);
                (*audio_queue)->Enqueue(audio_queue, samples, sizeof(output[0]));
            }
            level += (state.count - level) * 0.02;
        }
        pthread_mutex_unlock(&audio_lock);
        next += (int64_t)(period * (1.0 + limitf((float)(level - MIX_TARGET) * 0.01f, -0.03f, 0.03f)));
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t at = now.tv_sec * 1000000000LL + now.tv_nsec;
        if (next < at - 30000000) { ++late; next = at; }
        if (++ticks >= 10 * MIX_RATE / MIX_FRAMES) {
            unsigned playing = 0;
            pthread_mutex_lock(&audio_lock);
            char voices[200] = "";
            size_t used = 0;
            for (SoundBuffer *b = buffers; b; b = b->next) {
                if (!b->playing) continue;
                ++playing;
                if (b->blocks && used < sizeof(voices) - 48)
                    used += (size_t)snprintf(voices + used, sizeof(voices) - used, " [%u B %u Hz x%u: %u/%u stale]",
                                             b->bytes, b->frequency, b->format.channels, b->stale, b->blocks);
                b->stale = b->blocks = 0;
            }
            bool paused = sound_paused;
            pthread_mutex_unlock(&audio_lock);
            recomp_android_log(ANDROID_LOG_INFO, "recomp",
                "Audio: %u empty queue, %u late wakes in 10 s; queue %.1f, %u voices, peak %d%s%s",
                empty, late, level, playing, atomic_exchange(&mix_peak, 0), paused ? ", paused" : "", voices);
            empty = late = ticks = 0;
        }
        struct timespec deadline = { next / 1000000000LL, next % 1000000000LL };
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL) == EINTR) {}
    }
    return NULL;
}

// Pausing stops the OpenSL player so nothing is heard while the app is in the
// background. The guest keeps its own buffers; mixing resumes on return.

static void apply_play_state_locked(void) {
    if (player_play)
        (*player_play)->SetPlayState(player_play,
                                     sound_paused ? SL_PLAYSTATE_PAUSED : SL_PLAYSTATE_PLAYING);
}

void win32_set_sound_paused(bool paused) {
    pthread_mutex_lock(&audio_lock);
    sound_paused = paused;
    apply_play_state_locked();
    pthread_mutex_unlock(&audio_lock);
}

static void destroy_output(SLObjectItf old_player, SLObjectItf old_mix, SLObjectItf old_engine) {
    if (old_player) (*old_player)->Destroy(old_player);
    if (old_mix) (*old_mix)->Destroy(old_mix);
    if (old_engine) (*old_engine)->Destroy(old_engine);
}

static bool start_output(void) {
    pthread_mutex_lock(&audio_lock);
    if (audio_queue) { pthread_mutex_unlock(&audio_lock); return true; }
    SLObjectItf e = NULL, m = NULL, p = NULL;
    SLEngineItf engine_api;
    SLPlayItf play;
    SLAndroidSimpleBufferQueueItf queue;
    SLresult status;
    const SLInterfaceID apis[] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
    const SLboolean required[] = {SL_BOOLEAN_TRUE};
    SLDataLocator_AndroidSimpleBufferQueue loc = { SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, MIX_BUFFERS };
    SLDataFormat_PCM format = { SL_DATAFORMAT_PCM, 2, SL_SAMPLINGRATE_44_1,
        SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16,
        SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT, SL_BYTEORDER_LITTLEENDIAN };
    SLDataSource source = { &loc, &format };
    SLDataLocator_OutputMix sink_loc = { SL_DATALOCATOR_OUTPUTMIX, NULL };
    SLDataSink sink = { &sink_loc, NULL };

#define SL_CHECK(call) do { status = (call); if (status != SL_RESULT_SUCCESS) goto failed; } while (0)
    SL_CHECK(slCreateEngine(&e, 0, NULL, 0, NULL, NULL));
    SL_CHECK((*e)->Realize(e, SL_BOOLEAN_FALSE));
    SL_CHECK((*e)->GetInterface(e, SL_IID_ENGINE, &engine_api));
    SL_CHECK((*engine_api)->CreateOutputMix(engine_api, &m, 0, NULL, NULL));
    SL_CHECK((*m)->Realize(m, SL_BOOLEAN_FALSE));
    sink_loc.outputMix = m;
    SL_CHECK((*engine_api)->CreateAudioPlayer(engine_api, &p, &source, &sink, 1, apis, required));
    SL_CHECK((*p)->Realize(p, SL_BOOLEAN_FALSE));
    SL_CHECK((*p)->GetInterface(p, SL_IID_PLAY, &play));
    SL_CHECK((*p)->GetInterface(p, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &queue));
    memset(output, 0, sizeof(output));
    for (unsigned i = 0; i < MIX_TARGET; ++i)
        SL_CHECK((*queue)->Enqueue(queue, output[i], sizeof(output[i])));
    SL_CHECK((*play)->SetPlayState(play, SL_PLAYSTATE_PLAYING));
#undef SL_CHECK

    engine = e;
    output_mix = m;
    player = p;
    audio_queue = queue;
    player_play = play;
    apply_play_state_locked();
    next_output = MIX_TARGET;
    reported_samples = false;
    atomic_store(&mixer_running, true);
    if (pthread_create(&mixer_thread, NULL, mixer_main, NULL) != 0) {
        atomic_store(&mixer_running, false);
        recomp_android_log(ANDROID_LOG_ERROR, "recomp", "DirectSound: no mixer thread");
    }
    pthread_mutex_unlock(&audio_lock);
    recomp_android_log(ANDROID_LOG_INFO, "recomp", "DirectSound: OpenSL ES at %u Hz stereo", MIX_RATE);
    return true;
failed:
    pthread_mutex_unlock(&audio_lock);
    destroy_output(p, m, e);
    recomp_android_log(ANDROID_LOG_ERROR, "recomp", "DirectSound: OpenSL ES setup failed (%u)", status);
    return false;
}

void win32_shutdown_sound(void) {
    if (atomic_exchange(&mixer_running, false)) pthread_join(mixer_thread, NULL);
    pthread_mutex_lock(&audio_lock);
    SLObjectItf p = player, m = output_mix, e = engine;
    audio_queue = NULL;
    player_play = NULL;
    player = output_mix = engine = NULL;
    pthread_mutex_unlock(&audio_lock);
    destroy_output(p, m, e);
}

static void destroy_sound(void *impl, uint32_t object) {
    (void)object;
    free(impl);
}

static void destroy_buffer(void *impl, uint32_t object) {
    SoundBuffer *b = impl;
    pthread_mutex_lock(&audio_lock);
    SoundBuffer **slot = &buffers;
    while (*slot && *slot != b) slot = &(*slot)->next;
    if (*slot) *slot = b->next;
    if (b->sound->primary == object) b->sound->primary = 0;
    pthread_mutex_unlock(&audio_lock);
    guest_free(b->memory);
    uint32_t root = b->root;
    free(b);
    com_release(root);
}

static void destroy_view(void *impl, uint32_t object) {
    SoundBuffer *b = impl;
    pthread_mutex_lock(&audio_lock);
    if (b->view == object) b->view = 0;
    pthread_mutex_unlock(&audio_lock);
    com_release(b->self);
}

static const ComGuid iid_sound = {0x279afa83, 0x4981, 0x11ce, {0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60}};
static const ComGuid iid_listener = {0x279afa84, 0x4981, 0x11ce, {0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60}};
static const ComGuid iid_buffer = {0x279afa85, 0x4981, 0x11ce, {0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60}};
static const ComGuid iid_spatial = {0x279afa86, 0x4981, 0x11ce, {0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60}};
static const ComGuid iid_unknown = {0, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};

static void Buffer_QueryInterface(Cpu *cpu) {
    SoundBuffer *b = com_impl(ARG32(0), &buffer_class);
    uint32_t guid = ARG32(1), out = ARG32(2);
    bool listener = b && (b->flags & DS_PRIMARY) && (b->flags & DS_CTRL3D);
    bool spatial = b && !(b->flags & DS_PRIMARY) && (b->flags & DS_CTRL3D);
    ComClass *view = listener && com_guid_equals(guid, &iid_listener) ? &listener_class :
                     spatial && com_guid_equals(guid, &iid_spatial) ? &spatial_class : NULL;
    if (!out || !view) { com_QueryInterface(cpu); return; }
    pthread_mutex_lock(&audio_lock);
    if (!com_add_ref(b->view)) {
        b->view = com_new(view, b);
        if (b->view) com_add_ref(b->self);
    }
    uint32_t object = b->view;
    pthread_mutex_unlock(&audio_lock);
    recomp_write32(out, object);
    return_stdcall(cpu, object ? S_OK : E_OUTOFMEMORY, 3);
}

static void View_QueryInterface(Cpu *cpu) {
    uint32_t out = ARG32(2), guid = ARG32(1);
    SoundBuffer *b = com_impl(ARG32(0), NULL);
    if (b && out && (com_guid_equals(guid, &iid_unknown) || com_guid_equals(guid, &iid_buffer))) {
        com_add_ref(b->self);
        recomp_write32(out, b->self);
        return_stdcall(cpu, S_OK, 3);
    } else com_QueryInterface(cpu);
}

#define SOUND_METHOD(iface, name)                                               \
    static void locked_##iface##_##name(Cpu *cpu);                               \
    COM_METHOD(iface, name) {                                                    \
        pthread_mutex_lock(&audio_lock);                                        \
        locked_##iface##_##name(cpu);                                           \
        pthread_mutex_unlock(&audio_lock);                                      \
    }                                                                           \
    static void locked_##iface##_##name(Cpu *cpu)
#define RESULT(value, args) return_stdcall(cpu, value, args)
#define BUFFER SoundBuffer *b = com_impl(ARG32(0), NULL)
#define SOUND Sound *ds = com_impl(ARG32(0), &sound_class)

SOUND_METHOD(Sound, CreateSoundBuffer) {
    SOUND;
    uint32_t desc = ARG32(1), out = ARG32(2);
    if (!out) { RESULT(DS_INVALIDPARAM, 4); return; }
    recomp_write32(out, 0);
    if (!desc || ARG32(3) || (recomp_read32(desc) != 36 && recomp_read32(desc) != 20)) {
        RESULT(DS_INVALIDPARAM, 4); return;
    }
    uint32_t flags = recomp_read32(desc + 4), bytes = recomp_read32(desc + 8);
    uint32_t wave = recomp_read32(desc + 16);
    bool primary = (flags & DS_PRIMARY) != 0;
    WaveFormat format = {1, 2, MIX_RATE, MIX_RATE * 4, 4, 16};
    if (primary) {
        if (wave || bytes) { RESULT(DS_INVALIDPARAM, 4); return; }
        if (com_add_ref(ds->primary)) {
            recomp_write32(out, ds->primary);
            RESULT(S_OK, 4); return;
        }
    } else {
        if (!wave) { RESULT(DS_INVALIDPARAM, 4); return; }
        format = read_wave_format(wave);
        if (!is_pcm(format) || ((flags & DS_CTRL3D) && format.channels != 1)) {
            RESULT(DS_BADFORMAT, 4); return;
        }
        if (bytes < format.alignment || bytes > 0x0fffffffu || bytes % format.alignment) {
            RESULT(DS_INVALIDPARAM, 4); return;
        }
    }
    SoundBuffer *b = calloc(1, sizeof(*b));
    if (!b) { RESULT(E_OUTOFMEMORY, 4); return; }
    if (!primary) {
        b->memory = guest_alloc_zeroed(bytes);
        if (!b->memory) goto no_memory;
        b->samples = guest_ptr(b->memory);
        if (format.bits == 8) memset(b->samples, 128, bytes);
    }
    b->sound = ds;
    b->root = ARG32(0);
    b->flags = flags;
    b->bytes = bytes;
    b->format = format;
    b->frequency = format.rate;
    b->spatial = (Spatial){ .size = sizeof(Spatial), .inside = 360, .outside = 360,
                            .cone = {0, 0, 1}, .min_distance = 1, .max_distance = 1000000000.f };
    b->pending = b->spatial;
    b->self = com_new(&buffer_class, b);
    if (!b->self) goto no_memory;
    com_add_ref(b->root);
    b->next = buffers;
    buffers = b;
    if (primary) ds->primary = b->self;
    recomp_write32(out, b->self);
    RESULT(S_OK, 4);
    return;
no_memory:
    guest_free(b->memory);
    free(b);
    RESULT(E_OUTOFMEMORY, 4);
}

COM_METHOD(Sound, GetCaps) {
    uint32_t caps = ARG32(1);
    if (!caps || recomp_read32(caps) < 96) { RESULT(DS_INVALIDPARAM, 2); return; }
    uint32_t data[24] = { [0] = 96, [1] = 0x2f, [2] = 100, [3] = 200000, [4] = 1 };
    memcpy(guest_ptr(caps), data, sizeof(data));
    RESULT(S_OK, 2);
}

COM_METHOD(Sound, DuplicateSoundBuffer) {
    if (ARG32(2)) recomp_write32(ARG32(2), 0);
    RESULT(DS_UNSUPPORTED, 3);
}

SOUND_METHOD(Sound, SetCooperativeLevel) {
    SOUND;
    uint32_t level = ARG32(2);
    if (level < 1 || level > 3) { RESULT(DS_INVALIDPARAM, 3); return; }
    ds->level = level;
    RESULT(S_OK, 3);
}

COM_METHOD(Sound, Compact) { RESULT(S_OK, 1); }
COM_METHOD(Sound, GetSpeakerConfig) {
    uint32_t out = ARG32(1);
    if (out) recomp_write32(out, 4); // stereo
    RESULT(out ? S_OK : DS_INVALIDPARAM, 2);
}
COM_METHOD(Sound, SetSpeakerConfig) { RESULT(DS_CONTROLUNAVAIL, 2); }
COM_METHOD(Sound, Initialize) { RESULT(DS_ALREADYINITIALIZED, 2); }

SOUND_METHOD(Buffer, GetCaps) {
    BUFFER;
    uint32_t out = ARG32(1);
    if (!out || recomp_read32(out) < 20) { RESULT(DS_INVALIDPARAM, 2); return; }
    uint32_t data[] = {20, b->flags | 8, b->bytes, 0, 0}; // LOCSOFTWARE
    memcpy(guest_ptr(out), data, sizeof(data));
    RESULT(S_OK, 2);
}

static uint32_t write_cursor(const SoundBuffer *b) {
    if (!b->bytes) return 0;
    uint32_t frames = (uint32_t)b->position;
    if (b->playing) frames += 2 * MIX_FRAMES * b->frequency / MIX_RATE;
    return frames * b->format.alignment % b->bytes;
}

SOUND_METHOD(Buffer, GetCurrentPosition) {
    BUFFER;
    if (ARG32(1)) recomp_write32(ARG32(1), (uint32_t)b->position * b->format.alignment);
    if (ARG32(2)) recomp_write32(ARG32(2), write_cursor(b));
    RESULT(S_OK, 3);
}

SOUND_METHOD(Buffer, GetFormat) {
    BUFFER;
    uint32_t out = ARG32(1), size = ARG32(2), needed = 18;
    if (ARG32(3)) recomp_write32(ARG32(3), needed);
    if (out && size < 16) { RESULT(DS_INVALIDPARAM, 4); return; }
    if (out) {
        recomp_write16(out, b->format.tag);
        recomp_write16(out + 2, b->format.channels);
        recomp_write32(out + 4, b->format.rate);
        recomp_write32(out + 8, b->format.bytes_per_second);
        recomp_write16(out + 12, b->format.alignment);
        recomp_write16(out + 14, b->format.bits);
        if (size >= needed) recomp_write16(out + 16, 0);
    }
    RESULT(S_OK, 4);
}

#define BUFFER_CONTROL(name, field, cap, min_value, max_value)                   \
    SOUND_METHOD(Buffer, Get##name) {                                          \
        BUFFER;                                                                 \
        uint32_t out = ARG32(1);                                                \
        if (!(b->flags & cap)) { RESULT(DS_CONTROLUNAVAIL, 2); return; }          \
        if (out) recomp_write32(out, b->field);                                  \
        RESULT(out ? S_OK : DS_INVALIDPARAM, 2);                                 \
    }                                                                           \
    SOUND_METHOD(Buffer, Set##name) {                                          \
        BUFFER;                                                                 \
        int32_t value = (int32_t)ARG32(1);                                       \
        if (!(b->flags & cap)) { RESULT(DS_CONTROLUNAVAIL, 2); return; }          \
        if (cap == DS_CTRLFREQUENCY && value == 0) value = (int32_t)b->format.rate;\
        if (value < min_value || value > max_value) { RESULT(DS_INVALIDPARAM, 2); return; }\
        b->field = value;                                                       \
        RESULT(S_OK, 2);                                                        \
    }

BUFFER_CONTROL(Volume, volume, DS_CTRLVOLUME, -10000, 0)
BUFFER_CONTROL(Pan, pan, DS_CTRLPAN, -10000, 10000)
BUFFER_CONTROL(Frequency, frequency, DS_CTRLFREQUENCY, 100, 200000)

SOUND_METHOD(Buffer, GetStatus) {
    BUFFER;
    uint32_t out = ARG32(1);
    if (out) recomp_write32(out, b->playing ? 1 | (b->looping ? DS_STATUS_LOOPING : 0) : 0);
    RESULT(out ? S_OK : DS_INVALIDPARAM, 2);
}
COM_METHOD(Buffer, Initialize) { RESULT(DS_ALREADYINITIALIZED, 3); }

SOUND_METHOD(Buffer, Lock) {
    BUFFER;
    uint32_t offset = ARG32(1), bytes = ARG32(2), flags = ARG32(7);
    uint32_t ptr1 = ARG32(3), count1 = ARG32(4), ptr2 = ARG32(5), count2 = ARG32(6);
    if (!b->samples || b->locked) { RESULT(DS_INVALIDCALL, 8); return; }
    if (!ptr1 || !count1 || flags & ~(DS_LOCK_FROM_CURSOR | DS_LOCK_ENTIRE)) {
        RESULT(DS_INVALIDPARAM, 8); return;
    }
    if (flags & DS_LOCK_FROM_CURSOR) offset = write_cursor(b);
    if (flags & DS_LOCK_ENTIRE) { offset = 0; bytes = b->bytes; }
    if (offset >= b->bytes || bytes > b->bytes) { RESULT(DS_INVALIDPARAM, 8); return; }
    uint32_t first = b->bytes - offset;
    if (first > bytes) first = bytes;
    uint32_t second = ptr2 && count2 ? bytes - first : 0;
    recomp_write32(ptr1, b->memory + offset);
    recomp_write32(count1, first);
    if (ptr2) recomp_write32(ptr2, second ? b->memory : 0);
    if (count2) recomp_write32(count2, second);
    b->first = offset;
    b->first_size = first;
    b->second_size = second;
    b->locked = true;
    RESULT(S_OK, 8);
}

SOUND_METHOD(Buffer, Unlock) {
    BUFFER;
    uint32_t p1 = ARG32(1), n1 = ARG32(2), p2 = ARG32(3), n2 = ARG32(4);
    if (!b->locked) { RESULT(DS_INVALIDCALL, 5); return; }
    if (p1 != b->memory + b->first || n1 > b->first_size ||
        n2 > b->second_size || (n2 && p2 != b->memory)) {
        RESULT(DS_INVALIDPARAM, 5); return;
    }
    b->locked = false;
    RESULT(S_OK, 5);
}

SOUND_METHOD(Buffer, Play) {
    BUFFER;
    uint32_t flags = ARG32(3);
    if (ARG32(1) || flags & ~DS_LOOPING || ((b->flags & DS_PRIMARY) && !(flags & DS_LOOPING))) {
        RESULT(DS_INVALIDPARAM, 4); return;
    }
    b->playing = true;
    b->looping = (flags & DS_LOOPING) != 0;
    RESULT(S_OK, 4);
}

SOUND_METHOD(Buffer, SetCurrentPosition) {
    BUFFER;
    if (!b->samples || ARG32(1) >= b->bytes) { RESULT(DS_INVALIDPARAM, 2); return; }
    b->position = ARG32(1) / b->format.alignment;
    RESULT(S_OK, 2);
}

SOUND_METHOD(Buffer, SetFormat) {
    BUFFER;
    if (!(b->flags & DS_PRIMARY)) { RESULT(DS_INVALIDCALL, 2); return; }
    if (b->sound->level < 2) { RESULT(DS_PRIOLEVELNEEDED, 2); return; }
    if (!ARG32(1)) { RESULT(DS_INVALIDPARAM, 2); return; }
    WaveFormat format = read_wave_format(ARG32(1));
    if (!is_pcm(format)) { RESULT(DS_BADFORMAT, 2); return; }
    b->format = format;
    b->frequency = format.rate;
    RESULT(S_OK, 2);
}

SOUND_METHOD(Buffer, Stop) {
    BUFFER;
    b->playing = false;
    RESULT(S_OK, 1);
}
COM_METHOD(Buffer, Restore) { RESULT(S_OK, 1); }

// The Windows 3D interfaces take immediate or deferred changes. Updating both
// copies for immediate calls preserves any pending changes to other fields.
static uint32_t change_3d(SoundBuffer *b, bool is_spatial, void *active, void *pending,
                          const void *data, size_t size, uint32_t apply) {
    if (apply > DS3D_DEFERRED) return DS_INVALIDPARAM;
    memcpy(pending, data, size);
    if (!apply) {
        memcpy(active, data, size);
    } else if (is_spatial) {
        b->spatial_dirty = true;
        b->sound->any_spatial_dirty = true;
    }
    return S_OK;
}

static bool valid_spatial(const Spatial *s) {
    return s->inside <= s->outside && s->outside <= 360 &&
           s->outside_volume >= -10000 && s->outside_volume <= 0 &&
           isfinite(s->min_distance) && s->min_distance > 0 &&
           isfinite(s->max_distance) && s->max_distance >= s->min_distance && s->mode <= DS3D_DISABLE;
}

static bool valid_listener(const Listener *l) {
    return isfinite(l->distance_factor) && l->distance_factor > 0 &&
           l->rolloff >= 0 && l->rolloff <= 10 && l->doppler >= 0 && l->doppler <= 10;
}

#define SPATIAL BUFFER; bool is_spatial = true; Spatial *state = &b->spatial, *pending = &b->pending
#define LISTENER BUFFER; bool is_spatial = false; Listener *state = &b->sound->listener, *pending = &b->sound->pending
#define ALL_3D(iface, setup, type, valid)                                       \
    SOUND_METHOD(iface, GetAllParameters) {                                    \
        setup; (void)pending; (void)is_spatial;                                 \
        uint32_t out = ARG32(1);                                                \
        bool ok = out && recomp_read32(out) == sizeof(*state);                  \
        if (ok) memcpy(guest_ptr(out), state, sizeof(*state));                   \
        RESULT(ok ? S_OK : DS_INVALIDPARAM, 2);                                  \
    }                                                                           \
    SOUND_METHOD(iface, SetAllParameters) {                                    \
        setup;                                                                  \
        uint32_t src = ARG32(1);                                                \
        if (!src || recomp_read32(src) != sizeof(*state)) {                      \
            RESULT(DS_INVALIDPARAM, 3); return;                                  \
        }                                                                       \
        type value;                                                             \
        memcpy(&value, guest_ptr(src), sizeof(value));                           \
        RESULT(valid(&value) ? change_3d(b, is_spatial, state, pending, &value, sizeof(value), ARG32(2))\
                             : DS_INVALIDPARAM, 3);                            \
    }
ALL_3D(Spatial, SPATIAL, Spatial, valid_spatial)
ALL_3D(Listener, LISTENER, Listener, valid_listener)

#define FIELD_3D(iface, setup, name, field, type, read_value, valid)             \
    SOUND_METHOD(iface, Get##name) {                                            \
        setup; (void)pending; (void)is_spatial;                                 \
        uint32_t out = ARG32(1);                                                \
        if (out) memcpy(guest_ptr(out), &state->field, sizeof(state->field));     \
        RESULT(out ? S_OK : DS_INVALIDPARAM, 2);                                 \
    }                                                                           \
    SOUND_METHOD(iface, Set##name) {                                            \
        setup;                                                                  \
        type value = read_value;                                                \
        RESULT((valid) ? change_3d(b, is_spatial, &state->field, &pending->field, &value,\
                                    sizeof(value), ARG32(2)) : DS_INVALIDPARAM, 3);\
    }
FIELD_3D(Spatial, SPATIAL, ConeOutsideVolume, outside_volume, int32_t, ARG32(1), value >= -10000 && value <= 0)
FIELD_3D(Spatial, SPATIAL, MaxDistance, max_distance, float, argf32(cpu, 1), isfinite(value) && value >= pending->min_distance)
FIELD_3D(Spatial, SPATIAL, MinDistance, min_distance, float, argf32(cpu, 1), value > 0 && value <= pending->max_distance)
FIELD_3D(Spatial, SPATIAL, Mode, mode, uint32_t, ARG32(1), value <= DS3D_DISABLE)
FIELD_3D(Listener, LISTENER, DistanceFactor, distance_factor, float, argf32(cpu, 1), value > 0 && isfinite(value))
FIELD_3D(Listener, LISTENER, DopplerFactor, doppler, float, argf32(cpu, 1), value >= 0 && value <= 10)
FIELD_3D(Listener, LISTENER, RolloffFactor, rolloff, float, argf32(cpu, 1), value >= 0 && value <= 10)

static Vector vector_arg(const Cpu *cpu, unsigned i) {
    return (Vector){ argf32(cpu, i), argf32(cpu, i + 1), argf32(cpu, i + 2) };
}

#define VECTOR_3D(iface, setup, name, field)                                     \
    SOUND_METHOD(iface, Get##name) {                                            \
        setup; (void)pending; (void)is_spatial;                                 \
        uint32_t out = ARG32(1);                                                \
        if (out) memcpy(guest_ptr(out), &state->field, sizeof(Vector));           \
        RESULT(out ? S_OK : DS_INVALIDPARAM, 2);                                 \
    }                                                                           \
    SOUND_METHOD(iface, Set##name) {                                            \
        setup;                                                                  \
        Vector v = vector_arg(cpu, 1);                                          \
        RESULT(change_3d(b, is_spatial, &state->field, &pending->field, &v, sizeof(v), ARG32(4)), 5);\
    }
VECTOR_3D(Spatial, SPATIAL, ConeOrientation, cone)
VECTOR_3D(Spatial, SPATIAL, Position, position)
VECTOR_3D(Spatial, SPATIAL, Velocity, velocity)
VECTOR_3D(Listener, LISTENER, Position, position)
VECTOR_3D(Listener, LISTENER, Velocity, velocity)

SOUND_METHOD(Spatial, GetConeAngles) {
    SPATIAL;
    (void)pending; (void)is_spatial;
    if (!ARG32(1) || !ARG32(2)) { RESULT(DS_INVALIDPARAM, 3); return; }
    recomp_write32(ARG32(1), state->inside);
    recomp_write32(ARG32(2), state->outside);
    RESULT(S_OK, 3);
}

SOUND_METHOD(Spatial, SetConeAngles) {
    SPATIAL;
    uint32_t angles[] = {ARG32(1), ARG32(2)};
    RESULT(angles[0] <= angles[1] && angles[1] <= 360
           ? change_3d(b, is_spatial, &state->inside, &pending->inside, angles, sizeof(angles), ARG32(3))
           : DS_INVALIDPARAM, 4);
}

SOUND_METHOD(Listener, GetOrientation) {
    LISTENER;
    (void)pending; (void)is_spatial;
    if (!ARG32(1) || !ARG32(2)) { RESULT(DS_INVALIDPARAM, 3); return; }
    memcpy(guest_ptr(ARG32(1)), &state->front, sizeof(Vector));
    memcpy(guest_ptr(ARG32(2)), &state->top, sizeof(Vector));
    RESULT(S_OK, 3);
}

SOUND_METHOD(Listener, SetOrientation) {
    LISTENER;
    Vector orientation[] = {vector_arg(cpu, 1), vector_arg(cpu, 4)};
    RESULT(change_3d(b, is_spatial, &state->front, &pending->front, orientation, sizeof(orientation), ARG32(7)), 8);
}

SOUND_METHOD(Listener, CommitDeferredSettings) {
    LISTENER;
    (void)is_spatial;
    *state = *pending;
    if (b->sound->any_spatial_dirty) {
        b->sound->any_spatial_dirty = false;
        for (SoundBuffer *voice = buffers; voice; voice = voice->next) {
            if (voice->spatial_dirty && voice->sound == b->sound) {
                voice->spatial = voice->pending;
                voice->spatial_dirty = false;
            }
        }
    }
    RESULT(S_OK, 1);
}

static const RecompFn sound_methods[] = {
    com_QueryInterface, com_AddRef, com_Release, Sound_CreateSoundBuffer, Sound_GetCaps,
    Sound_DuplicateSoundBuffer, Sound_SetCooperativeLevel, Sound_Compact,
    Sound_GetSpeakerConfig, Sound_SetSpeakerConfig, Sound_Initialize
};
static const RecompFn buffer_methods[] = {
    Buffer_QueryInterface, com_AddRef, com_Release, Buffer_GetCaps, Buffer_GetCurrentPosition,
    Buffer_GetFormat, Buffer_GetVolume, Buffer_GetPan, Buffer_GetFrequency, Buffer_GetStatus,
    Buffer_Initialize, Buffer_Lock, Buffer_Play, Buffer_SetCurrentPosition, Buffer_SetFormat,
    Buffer_SetVolume, Buffer_SetPan, Buffer_SetFrequency, Buffer_Stop, Buffer_Unlock, Buffer_Restore
};
static const RecompFn spatial_methods[] = {
    View_QueryInterface, com_AddRef, com_Release, Spatial_GetAllParameters, Spatial_GetConeAngles,
    Spatial_GetConeOrientation, Spatial_GetConeOutsideVolume, Spatial_GetMaxDistance,
    Spatial_GetMinDistance, Spatial_GetMode, Spatial_GetPosition, Spatial_GetVelocity,
    Spatial_SetAllParameters, Spatial_SetConeAngles, Spatial_SetConeOrientation,
    Spatial_SetConeOutsideVolume, Spatial_SetMaxDistance, Spatial_SetMinDistance,
    Spatial_SetMode, Spatial_SetPosition, Spatial_SetVelocity
};
static const RecompFn listener_methods[] = {
    View_QueryInterface, com_AddRef, com_Release, Listener_GetAllParameters,
    Listener_GetDistanceFactor, Listener_GetDopplerFactor, Listener_GetOrientation,
    Listener_GetPosition, Listener_GetRolloffFactor, Listener_GetVelocity,
    Listener_SetAllParameters, Listener_SetDistanceFactor, Listener_SetDopplerFactor,
    Listener_SetOrientation, Listener_SetPosition, Listener_SetRolloffFactor,
    Listener_SetVelocity, Listener_CommitDeferredSettings
};

#define SOUND_CLASS(name, description, destructor)                                     \
    static const ComGuid *const name##_iids[] = { &iid_##name, NULL };                    \
    static ComClass name##_class = {                                                     \
        description, name##_methods, sizeof(name##_methods) / sizeof(RecompFn),          \
        name##_iids, destructor, 0                                                      \
    }
SOUND_CLASS(sound, "IDirectSound", destroy_sound);
SOUND_CLASS(buffer, "IDirectSoundBuffer", destroy_buffer);
SOUND_CLASS(spatial, "IDirectSound3DBuffer", destroy_view);
SOUND_CLASS(listener, "IDirectSound3DListener", destroy_view);

WIN32_IMPORT(dsound, DirectSoundCreate) {
    uint32_t out = ARG32(1);
    if (!out) { RESULT(DS_INVALIDPARAM, 3); return; }
    recomp_write32(out, 0);
    if (ARG32(2)) { RESULT(DS_INVALIDPARAM, 3); return; }
    if (!start_output()) { RESULT(DS_NODRIVER, 3); return; }
    Sound *ds = calloc(1, sizeof(*ds));
    if (!ds) { RESULT(E_OUTOFMEMORY, 3); return; }
    ds->level = 1;
    ds->listener = (Listener){ .size = sizeof(Listener), .front = {0, 0, 1}, .top = {0, 1, 0},
                               .distance_factor = 1, .rolloff = 1, .doppler = 1 };
    ds->pending = ds->listener;
    uint32_t object = com_new(&sound_class, ds);
    if (!object) free(ds);
    recomp_write32(out, object);
    RESULT(object ? S_OK : E_OUTOFMEMORY, 3);
}
