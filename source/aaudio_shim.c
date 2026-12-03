/* aaudio_shim.c -- Android AAudio for Unity 6's FMOD, backed by SDL2 audio.
 *
 * Unity 6's FMOD selects AAudio on API 27+ (this loader reports 33) and does
 * not fall back to OpenSL when libaaudio.so is missing: init fails with
 * FMOD_ERR_OUTPUT_INIT (60) and the game runs silent. This implements the
 * output-stream slice of AAudio FMOD uses. A stream with a data callback is
 * driven from SDL's audio thread; one without is fed through
 * AAudioStream_write into SDL's queue.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <SDL2/SDL.h>
#include <switch.h>

#include "util.h"

#define AAUDIO_OK                       0
#define AAUDIO_ERROR_ILLEGAL_ARGUMENT  (-898)
#define AAUDIO_ERROR_INTERNAL          (-896)
#define AAUDIO_ERROR_INVALID_STATE     (-895)
#define AAUDIO_ERROR_UNIMPLEMENTED     (-890)
#define AAUDIO_ERROR_NO_MEMORY         (-887)

#define AAUDIO_FORMAT_UNSPECIFIED 0
#define AAUDIO_FORMAT_PCM_I16     1
#define AAUDIO_FORMAT_PCM_FLOAT   2

#define AAUDIO_DIRECTION_OUTPUT 0

#define AAUDIO_STREAM_STATE_OPEN     2
#define AAUDIO_STREAM_STATE_STARTED  4
#define AAUDIO_STREAM_STATE_PAUSED   6
#define AAUDIO_STREAM_STATE_FLUSHED  8
#define AAUDIO_STREAM_STATE_STOPPED 10
#define AAUDIO_STREAM_STATE_CLOSED  12

#define AAUDIO_CALLBACK_RESULT_STOP 1

#define DEFAULT_RATE  48000
#define DEFAULT_BURST 256

typedef struct NxAAudioStream NxAAudioStream;
typedef int32_t (*nx_data_cb)(NxAAudioStream *, void *, void *, int32_t);
typedef void (*nx_error_cb)(NxAAudioStream *, void *, int32_t);

typedef struct {
  int32_t rate, channels, format, direction, burst, capacity;
  nx_data_cb data_cb;
  void *data_user;
  nx_error_cb error_cb;
  void *error_user;
} NxAAudioBuilder;

struct NxAAudioStream {
  NxAAudioBuilder cfg;
  SDL_AudioDeviceID dev;
  volatile int32_t state;
  volatile int64_t frames_written;
  volatile int64_t frames_read;
  int32_t frame_bytes;
  int32_t buffer_size;
};

static int32_t frame_bytes_of(const NxAAudioBuilder *c) {
  return c->channels * (c->format == AAUDIO_FORMAT_PCM_I16 ? 2 : 4);
}

static void SDLCALL nx_aaudio_sdl_cb(void *ud, Uint8 *out, int len) {
  /* FMOD's mixer reads its stack guard from tpidr_el0+0x28; SDL's audio
   * thread has no bionic TLS of its own. */
  static uint8_t tls[BIONIC_TLS_SIZE] __attribute__((aligned(16)));
  static int tls_ready;
  if (!tls_ready) { install_bionic_tls(tls); tls_ready = 1; }

  NxAAudioStream *s = (NxAAudioStream *)ud;
  if (s->state != AAUDIO_STREAM_STATE_STARTED || !s->cfg.data_cb) {
    memset(out, 0, (size_t)len);
    return;
  }
  const int32_t frames = len / s->frame_bytes;
  if (s->cfg.data_cb(s, s->cfg.data_user, out, frames) == AAUDIO_CALLBACK_RESULT_STOP)
    s->state = AAUDIO_STREAM_STATE_STOPPED;
  s->frames_read += frames;
  s->frames_written += frames;
}

/* ---- builder -------------------------------------------------------------- */

int32_t AAudio_createStreamBuilder(NxAAudioBuilder **out) {
  if (!out) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  NxAAudioBuilder *b = calloc(1, sizeof *b);
  if (!b) return AAUDIO_ERROR_NO_MEMORY;
  *out = b;
  return AAUDIO_OK;
}
static int32_t b_delete(NxAAudioBuilder *b) { free(b); return AAUDIO_OK; }
static void b_rate(NxAAudioBuilder *b, int32_t v) { b->rate = v; }
static void b_channels(NxAAudioBuilder *b, int32_t v) { b->channels = v; }
static void b_format(NxAAudioBuilder *b, int32_t v) { b->format = v; }
static void b_direction(NxAAudioBuilder *b, int32_t v) { b->direction = v; }
static void b_burst(NxAAudioBuilder *b, int32_t v) { b->burst = v; }
static void b_capacity(NxAAudioBuilder *b, int32_t v) { b->capacity = v; }
static void b_data_cb(NxAAudioBuilder *b, nx_data_cb cb, void *u) { b->data_cb = cb; b->data_user = u; }
static void b_error_cb(NxAAudioBuilder *b, nx_error_cb cb, void *u) { b->error_cb = cb; b->error_user = u; }

static int32_t b_open(NxAAudioBuilder *b, NxAAudioStream **out) {
  if (!b || !out) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  if (b->direction != AAUDIO_DIRECTION_OUTPUT) {
    debugLogNote("[aaudio] input stream requested -> unimplemented\n");
    return AAUDIO_ERROR_UNIMPLEMENTED;
  }
  NxAAudioStream *s = calloc(1, sizeof *s);
  if (!s) return AAUDIO_ERROR_NO_MEMORY;
  s->cfg = *b;
  if (s->cfg.rate <= 0) s->cfg.rate = DEFAULT_RATE;
  if (s->cfg.channels <= 0) s->cfg.channels = 2;
  if (s->cfg.format == AAUDIO_FORMAT_UNSPECIFIED) s->cfg.format = AAUDIO_FORMAT_PCM_FLOAT;
  if (s->cfg.burst <= 0) s->cfg.burst = DEFAULT_BURST;

  if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
  SDL_AudioSpec want, have;
  memset(&want, 0, sizeof want);
  want.freq = s->cfg.rate;
  want.channels = (Uint8)s->cfg.channels;
  want.format = s->cfg.format == AAUDIO_FORMAT_PCM_I16 ? AUDIO_S16SYS : AUDIO_F32SYS;
  want.samples = (Uint16)s->cfg.burst;
  want.callback = s->cfg.data_cb ? nx_aaudio_sdl_cb : NULL;
  want.userdata = s;
  s->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
  if (!s->dev) {
    debugLogNote("[aaudio] SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
    free(s);
    return AAUDIO_ERROR_INTERNAL;
  }
  s->cfg.burst = have.samples;
  s->frame_bytes = frame_bytes_of(&s->cfg);
  s->buffer_size = s->cfg.burst * 2;
  if (s->cfg.capacity < s->buffer_size) s->cfg.capacity = s->cfg.burst * 4;
  s->state = AAUDIO_STREAM_STATE_OPEN;
  *out = s;
  debugLogNote("[aaudio] open %d Hz, %d ch, %s, burst=%d, %s\n",
               s->cfg.rate, s->cfg.channels,
               s->cfg.format == AAUDIO_FORMAT_PCM_I16 ? "i16" : "f32",
               s->cfg.burst, s->cfg.data_cb ? "callback" : "write");
  return AAUDIO_OK;
}

/* ---- stream ---------------------------------------------------------------- */

static int32_t st_start(NxAAudioStream *s) {
  if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  s->state = AAUDIO_STREAM_STATE_STARTED;
  SDL_PauseAudioDevice(s->dev, 0);
  return AAUDIO_OK;
}
static int32_t st_pause(NxAAudioStream *s) {
  if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  SDL_PauseAudioDevice(s->dev, 1);
  s->state = AAUDIO_STREAM_STATE_PAUSED;
  return AAUDIO_OK;
}
static int32_t st_flush(NxAAudioStream *s) {
  if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  if (!s->cfg.data_cb) SDL_ClearQueuedAudio(s->dev);
  s->state = AAUDIO_STREAM_STATE_FLUSHED;
  return AAUDIO_OK;
}
static int32_t st_stop(NxAAudioStream *s) {
  if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  SDL_PauseAudioDevice(s->dev, 1);
  s->state = AAUDIO_STREAM_STATE_STOPPED;
  return AAUDIO_OK;
}
static int32_t st_close(NxAAudioStream *s) {
  if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  s->state = AAUDIO_STREAM_STATE_CLOSED;
  SDL_CloseAudioDevice(s->dev);
  free(s);
  return AAUDIO_OK;
}
static int32_t st_write(NxAAudioStream *s, const void *buf, int32_t frames, int64_t timeout_ns) {
  if (!s || !buf || frames < 0) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  if (s->cfg.data_cb) return AAUDIO_ERROR_INVALID_STATE;
  /* Pace like a blocking AAudio write: wait while the device holds more than
   * the configured buffer size. */
  const Uint32 limit = (Uint32)(s->buffer_size * s->frame_bytes);
  uint64_t waited = 0;
  while (SDL_GetQueuedAudioSize(s->dev) > limit) {
    if (timeout_ns <= 0 || (int64_t)waited >= timeout_ns) return 0;
    svcSleepThread(1000000);
    waited += 1000000;
  }
  SDL_QueueAudio(s->dev, buf, (Uint32)(frames * s->frame_bytes));
  s->frames_written += frames;
  return frames;
}
static int32_t st_wait_state(NxAAudioStream *s, int32_t input, int32_t *next, int64_t timeout) {
  (void)input; (void)timeout;
  if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  if (next) *next = s->state;
  return AAUDIO_OK;
}
static int32_t st_set_buffer(NxAAudioStream *s, int32_t frames) {
  if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  if (frames < s->cfg.burst) frames = s->cfg.burst;
  if (frames > s->cfg.capacity) frames = s->cfg.capacity;
  s->buffer_size = frames;
  return frames;
}
static int32_t st_timestamp(NxAAudioStream *s, int32_t clock, int64_t *pos, int64_t *ns) {
  (void)clock;
  if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
  if (s->state != AAUDIO_STREAM_STATE_STARTED) return AAUDIO_ERROR_INVALID_STATE;
  if (pos) *pos = s->frames_read;
  if (ns) *ns = (int64_t)armTicksToNs(armGetSystemTick());
  return AAUDIO_OK;
}
static int32_t st_rate(NxAAudioStream *s) { return s ? s->cfg.rate : 0; }
static int32_t st_channels(NxAAudioStream *s) { return s ? s->cfg.channels : 0; }
static int32_t st_format(NxAAudioStream *s) { return s ? s->cfg.format : 0; }
static int32_t st_burst(NxAAudioStream *s) { return s ? s->cfg.burst : 0; }
static int32_t st_buffer(NxAAudioStream *s) { return s ? s->buffer_size : 0; }
static int32_t st_capacity(NxAAudioStream *s) { return s ? s->cfg.capacity : 0; }
static int32_t st_state(NxAAudioStream *s) { return s ? s->state : 0; }
static int32_t st_direction(NxAAudioStream *s) { (void)s; return AAUDIO_DIRECTION_OUTPUT; }
static int64_t st_written(NxAAudioStream *s) { return s ? s->frames_written : 0; }
static int64_t st_read(NxAAudioStream *s) { return s ? s->frames_read : 0; }

static const char *convert_result(int32_t r) { return r == AAUDIO_OK ? "AAUDIO_OK" : "AAUDIO_ERROR"; }
static const char *convert_state(int32_t s) { (void)s; return "AAUDIO_STREAM_STATE"; }
static void aa_noop(void) {}
static int64_t aa_ret0(void) { return 0; }

static const struct { const char *name; void *fn; } k_aaudio[] = {
  { "AAudio_createStreamBuilder", (void *)AAudio_createStreamBuilder },
  { "AAudio_convertResultToText", (void *)convert_result },
  { "AAudio_convertStreamStateToText", (void *)convert_state },
  { "AAudioStreamBuilder_delete", (void *)b_delete },
  { "AAudioStreamBuilder_openStream", (void *)b_open },
  { "AAudioStreamBuilder_setSampleRate", (void *)b_rate },
  { "AAudioStreamBuilder_setChannelCount", (void *)b_channels },
  { "AAudioStreamBuilder_setSamplesPerFrame", (void *)b_channels },
  { "AAudioStreamBuilder_setFormat", (void *)b_format },
  { "AAudioStreamBuilder_setDirection", (void *)b_direction },
  { "AAudioStreamBuilder_setFramesPerDataCallback", (void *)b_burst },
  { "AAudioStreamBuilder_setBufferCapacityInFrames", (void *)b_capacity },
  { "AAudioStreamBuilder_setDataCallback", (void *)b_data_cb },
  { "AAudioStreamBuilder_setErrorCallback", (void *)b_error_cb },
  { "AAudioStream_requestStart", (void *)st_start },
  { "AAudioStream_requestPause", (void *)st_pause },
  { "AAudioStream_requestFlush", (void *)st_flush },
  { "AAudioStream_requestStop", (void *)st_stop },
  { "AAudioStream_close", (void *)st_close },
  { "AAudioStream_release", (void *)aa_ret0 },
  { "AAudioStream_write", (void *)st_write },
  { "AAudioStream_waitForStateChange", (void *)st_wait_state },
  { "AAudioStream_setBufferSizeInFrames", (void *)st_set_buffer },
  { "AAudioStream_getTimestamp", (void *)st_timestamp },
  { "AAudioStream_getSampleRate", (void *)st_rate },
  { "AAudioStream_getChannelCount", (void *)st_channels },
  { "AAudioStream_getSamplesPerFrame", (void *)st_channels },
  { "AAudioStream_getFormat", (void *)st_format },
  { "AAudioStream_getFramesPerBurst", (void *)st_burst },
  { "AAudioStream_getFramesPerDataCallback", (void *)st_burst },
  { "AAudioStream_getBufferSizeInFrames", (void *)st_buffer },
  { "AAudioStream_getBufferCapacityInFrames", (void *)st_capacity },
  { "AAudioStream_getState", (void *)st_state },
  { "AAudioStream_getDirection", (void *)st_direction },
  { "AAudioStream_getFramesWritten", (void *)st_written },
  { "AAudioStream_getFramesRead", (void *)st_read },
};

void *nx_aaudio_dlsym(const char *name) {
  if (!name || strncmp(name, "AAudio", 6)) return NULL;
  for (size_t i = 0; i < sizeof k_aaudio / sizeof k_aaudio[0]; i++)
    if (!strcmp(name, k_aaudio[i].name)) return k_aaudio[i].fn;
  /* Optional attributes (usage, content type, sharing/performance mode,
   * session, policies...) do not change SDL output: setters are no-ops and
   * getters report 0, AAudio's "unspecified"/default. */
  void *fn = !strncmp(name, "AAudioStreamBuilder_set", 23) ? (void *)aa_noop : (void *)aa_ret0;
  debugPrintf("[aaudio] dlsym(%s) -> %s\n", name, fn == (void *)aa_noop ? "no-op" : "0");
  return fn;
}
