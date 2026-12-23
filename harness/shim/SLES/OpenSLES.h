// The OpenSL ES subset dsound.c uses, backed by a real-time null device
// (harness/null_audio.c) so the game's streaming clock runs at normal speed.
#ifndef HARNESS_OPENSLES_H
#define HARNESS_OPENSLES_H
#include <stdint.h>
typedef uint32_t SLresult, SLboolean, SLuint32;
typedef const char *SLInterfaceID;
#define SL_BOOLEAN_FALSE 0u
#define SL_BOOLEAN_TRUE 1u
#define SL_RESULT_SUCCESS 0u
#define SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE 1u
#define SL_DATALOCATOR_OUTPUTMIX 2u
#define SL_DATAFORMAT_PCM 2u
#define SL_SAMPLINGRATE_44_1 44100000u
#define SL_PCMSAMPLEFORMAT_FIXED_16 16u
#define SL_SPEAKER_FRONT_LEFT 1u
#define SL_SPEAKER_FRONT_RIGHT 2u
#define SL_BYTEORDER_LITTLEENDIAN 2u
#define SL_PLAYSTATE_STOPPED 1u
#define SL_PLAYSTATE_PAUSED 2u
#define SL_PLAYSTATE_PLAYING 3u
extern const SLInterfaceID SL_IID_ANDROIDSIMPLEBUFFERQUEUE, SL_IID_ENGINE, SL_IID_PLAY;
typedef const struct SLObjectItf_ *const *SLObjectItf;
typedef const struct SLEngineItf_ *const *SLEngineItf;
typedef const struct SLPlayItf_ *const *SLPlayItf;
typedef struct { SLuint32 type, buffers; } SLDataLocator_AndroidSimpleBufferQueue;
typedef struct { SLuint32 type; SLObjectItf outputMix; } SLDataLocator_OutputMix;
typedef struct { SLuint32 type, channels, rate, bits, container, mask, order; } SLDataFormat_PCM;
typedef struct { void *locator, *format; } SLDataSource, SLDataSink;
struct SLObjectItf_ {
    SLresult (*Realize)(SLObjectItf, SLboolean);
    SLresult (*GetInterface)(SLObjectItf, SLInterfaceID, void *);
    void (*Destroy)(SLObjectItf);
};
struct SLEngineItf_ {
    SLresult (*CreateOutputMix)(SLEngineItf, SLObjectItf *, SLuint32, const SLInterfaceID *, const SLboolean *);
    SLresult (*CreateAudioPlayer)(SLEngineItf, SLObjectItf *, SLDataSource *, SLDataSink *, SLuint32,
                                  const SLInterfaceID *, const SLboolean *);
};
struct SLPlayItf_ { SLresult (*SetPlayState)(SLPlayItf, SLuint32); };
SLresult slCreateEngine(SLObjectItf *, SLuint32, const void *, SLuint32, const SLInterfaceID *, const SLboolean *);
#endif
