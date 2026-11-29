/* opensles.c -- minimal OpenSL ES for the game's audio, played through an
 * iOS RemoteIO audio unit.
 *
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx opensles.c)
 * Copyright (c) 2026 Yello4 (iOS port: RemoteIO output, resampling)
 * This software may be modified and distributed under the terms of the MIT
 * license. See LICENSE and THIRD_PARTY_NOTICES.md.
 *
 * Implements the slice of OpenSL ES 1.0.1 a buffer-queue audio engine uses:
 * Object (Realize/GetInterface/Destroy), Engine (CreateOutputMix,
 * CreateAudioPlayer) and per-player Play / Volume / (Android)BufferQueue.
 * All players are mixed in software into one 16-bit stereo stream that the
 * RemoteIO unit pulls; the buffer-queue "done" callback runs on the audio
 * thread, like Android's.
 */
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#endif

#include "log.h"
#include "opensles.h"
#include "so_util.h"

#define SL_RESULT_SUCCESS 0
#define SL_RESULT_PARAMETER_INVALID 2
#define SL_RESULT_BUFFER_INSUFFICIENT 7
#define SL_RESULT_FEATURE_UNSUPPORTED 12
#define SL_PLAYSTATE_STOPPED 1
#define SL_PLAYSTATE_PAUSED 2
#define SL_PLAYSTATE_PLAYING 3
#define SL_OBJECT_STATE_REALIZED 2

typedef uint32_t SLuint32;
typedef int32_t SLint32;
typedef uint32_t SLresult;
typedef uint32_t SLboolean;
typedef int16_t SLmillibel;
// 16-bit arguments are received as full 32-bit registers and narrowed by
// hand: Apple's ABI lets a callee assume the caller sign-extended them, but
// Android callers are not required to.
typedef uint32_t SLint16_raw;
typedef const void *SLInterfaceID;
typedef void *SLObjectItf;
typedef void (*slBufferQueueCallback)(void *caller, void *context);

typedef struct { SLuint32 formatType, numChannels, samplesPerSec, bitsPerSample, containerSize, channelMask, endianness; } SLDataFormat_PCM;
typedef struct { void *pLocator; void *pFormat; } SLDataSource;
typedef struct { void *pLocator; void *pFormat; } SLDataSink;

// interface ids: each is a unique non-NULL sentinel compared by pointer
#define DEF_IID(n) void *SL_IID_##n = &SL_IID_##n
DEF_IID(NULL); DEF_IID(OBJECT); DEF_IID(ENGINE); DEF_IID(ENGINECAPABILITIES); DEF_IID(OUTPUTMIX);
DEF_IID(PLAY); DEF_IID(BUFFERQUEUE); DEF_IID(ANDROIDSIMPLEBUFFERQUEUE); DEF_IID(VOLUME);
DEF_IID(PREFETCHSTATUS); DEF_IID(SEEK); DEF_IID(PLAYBACKRATE); DEF_IID(EFFECTSEND);
DEF_IID(ANDROIDCONFIGURATION); DEF_IID(ANDROIDEFFECT); DEF_IID(ANDROIDEFFECTSEND);
DEF_IID(ENVIRONMENTALREVERB); DEF_IID(PRESETREVERB); DEF_IID(EQUALIZER); DEF_IID(BASSBOOST);
DEF_IID(VIRTUALIZER); DEF_IID(MUTESOLO); DEF_IID(METADATAEXTRACTION); DEF_IID(DYNAMICINTERFACEMANAGEMENT);
DEF_IID(RECORD); DEF_IID(AUDIOIODEVICECAPABILITIES); DEF_IID(DEVICEVOLUME); DEF_IID(PITCH);
DEF_IID(RATEPITCH); DEF_IID(THREADSYNC);
#undef DEF_IID

typedef struct {
  SLresult (*Realize)(void *self, SLboolean async);
  SLresult (*Resume)(void *self, SLboolean async);
  SLresult (*GetState)(void *self, SLuint32 *pState);
  SLresult (*GetInterface)(void *self, SLInterfaceID iid, void *pInterface);
  SLresult (*RegisterCallback)(void *self, void *cb, void *ctx);
  void (*AbortAsyncOperation)(void *self);
  void (*Destroy)(void *self);
  SLresult (*SetPriority)(void *self, SLint32 priority, SLboolean preemptable);
  SLresult (*GetPriority)(void *self, SLint32 *pPriority, SLboolean *pPreemptable);
  SLresult (*SetLossOfControlInterfaces)(void *self, SLint16_raw n, SLInterfaceID *ids, SLboolean enabled);
} SLObjectItf_;

typedef struct {
  void *CreateLEDDevice, *CreateVibraDevice;
  SLresult (*CreateAudioPlayer)(void *self, SLObjectItf *pPlayer, SLDataSource *src, SLDataSink *snk,
                                SLuint32 n, const SLInterfaceID *ids, const SLboolean *req);
  void *CreateAudioRecorder, *CreateMidiPlayer, *CreateListener, *Create3DGroup;
  SLresult (*CreateOutputMix)(void *self, SLObjectItf *pMix, SLuint32 n, const SLInterfaceID *ids, const SLboolean *req);
  void *CreateMetadataExtractor, *CreateExtensionObject, *QueryNumSupportedInterfaces,
       *QuerySupportedInterfaces, *QueryNumSupportedExtensions, *QuerySupportedExtension, *IsExtensionSupported;
} SLEngineItf_;

typedef struct {
  SLresult (*SetPlayState)(void *self, SLuint32 state);
  SLresult (*GetPlayState)(void *self, SLuint32 *pState);
  SLresult (*GetDuration)(void *self, SLuint32 *pMsec);
  SLresult (*GetPosition)(void *self, SLuint32 *pMsec);
  SLresult (*RegisterCallback)(void *self, void *cb, void *ctx);
  SLresult (*SetCallbackEventsMask)(void *self, SLuint32 mask);
  SLresult (*GetCallbackEventsMask)(void *self, SLuint32 *pMask);
  SLresult (*SetMarkerPosition)(void *self, SLuint32 m);
  SLresult (*ClearMarkerPosition)(void *self);
  SLresult (*GetMarkerPosition)(void *self, SLuint32 *p);
  SLresult (*SetPositionUpdatePeriod)(void *self, SLuint32 m);
  SLresult (*GetPositionUpdatePeriod)(void *self, SLuint32 *p);
} SLPlayItf_;

typedef struct {
  SLresult (*Enqueue)(void *self, const void *pBuffer, SLuint32 size);
  SLresult (*Clear)(void *self);
  SLresult (*GetState)(void *self, void *pState);
  SLresult (*RegisterCallback)(void *self, slBufferQueueCallback cb, void *ctx);
} SLBufferQueueItf_;

typedef struct {
  SLresult (*SetVolumeLevel)(void *self, SLint16_raw level);
  SLresult (*GetVolumeLevel)(void *self, SLmillibel *p);
  SLresult (*GetMaxVolumeLevel)(void *self, SLmillibel *p);
  SLresult (*SetMute)(void *self, SLboolean mute);
  SLresult (*GetMute)(void *self, SLboolean *p);
  SLresult (*EnableStereoPosition)(void *self, SLboolean enable);
  SLresult (*IsEnabledStereoPosition)(void *self, SLboolean *p);
  SLresult (*SetStereoPosition)(void *self, SLint16_raw perMille);
  SLresult (*GetStereoPosition)(void *self, int16_t *p);
} SLVolumeItf_;

#define MAX_PLAYERS 32
#define BQ_SLOTS 16

typedef struct { const void *data; SLuint32 size; } BQBuffer;

typedef struct Player {
  const SLObjectItf_ *obj_vt;
  const SLPlayItf_ *play_vt;
  const SLBufferQueueItf_ *bq_vt;
  const SLVolumeItf_ *vol_vt;
  int channels, rate, bits, playing, muted;
  float gain;
  slBufferQueueCallback cb;
  void *cb_ctx;
  BQBuffer q[BQ_SLOTS];
  int q_head, q_tail;
  const uint8_t *cur;
  SLuint32 cur_size, cur_pos;
  uint64_t phase; // 32.32 fixed point resampling accumulator
  uint64_t frames_played;
  pthread_mutex_t lock;
} Player;

typedef struct { const SLObjectItf_ *obj_vt; } OutputMix;
typedef struct { const SLObjectItf_ *obj_vt; const SLEngineItf_ *eng_vt; } Engine;

#define CONTAINER(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))

static Player *g_players[MAX_PLAYERS];
static int g_player_count = 0;
static pthread_mutex_t g_reg_lock;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static int g_dev_rate = 0;
static int g_paused = 0;

static void init_locks(void) {
  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE); // Destroy may run inside a callback
  pthread_mutex_init(&g_reg_lock, &a);
  pthread_mutexattr_destroy(&a);
}

static float mb_to_linear(int mb) { return mb <= -9600 ? 0.0f : powf(10.0f, (float)mb / 2000.0f); }

static int player_alive(Player *p) {
  for (int j = 0; j < g_player_count; j++) if (g_players[j] == p) return 1;
  return 0;
}

static void mix_player(Player *p, int32_t *acc, int frames) {
  if (!p->playing) return;
  const float g = p->muted ? 0.0f : p->gain;
  const int bpf = p->channels * (p->bits / 8); // bytes per input frame
  const uint64_t step = ((uint64_t)p->rate << 32) / (uint64_t)(g_dev_rate ? g_dev_rate : p->rate);
  for (int i = 0; i < frames; i++) {
    if (!p->cur || p->cur_pos + (SLuint32)bpf > p->cur_size) {
      if (p->cur) {
        p->cur = NULL;
        if (p->cb) {
          p->cb(&p->bq_vt, p->cb_ctx); // game enqueues the next buffer
          if (!player_alive(p)) return;
        }
      }
      pthread_mutex_lock(&p->lock);
      int have = p->q_head != p->q_tail;
      BQBuffer b = { NULL, 0 };
      if (have) { b = p->q[p->q_head]; p->q_head = (p->q_head + 1) % BQ_SLOTS; }
      pthread_mutex_unlock(&p->lock);
      if (!have) break; // underrun: rest is silence
      p->cur = b.data; p->cur_size = b.size; p->cur_pos = 0;
      if (p->cur_size < (SLuint32)bpf) continue;
    }
    int32_t l, r;
    const uint8_t *s = p->cur + p->cur_pos;
    if (p->bits == 8) {
      l = ((int)s[0] - 128) << 8;
      r = p->channels >= 2 ? ((int)s[1] - 128) << 8 : l;
    } else {
      const int16_t *s16 = (const int16_t *)s;
      l = s16[0];
      r = p->channels >= 2 ? s16[1] : l;
    }
    acc[i * 2] += (int32_t)((float)l * g);
    acc[i * 2 + 1] += (int32_t)((float)r * g);
    p->phase += step;
    while (p->phase >= (1ull << 32)) { p->phase -= (1ull << 32); p->cur_pos += (SLuint32)bpf; p->frames_played++; }
  }
}

static void mix_all(int16_t *out, int frames) {
  static int32_t acc[8192 * 2];
  static int thread_ready = 0;
  if (!thread_ready) { crash_thread_init(); thread_ready = 1; }
  if (frames > 8192) frames = 8192;
  memset(acc, 0, (size_t)frames * 2 * sizeof(int32_t));
  pthread_mutex_lock(&g_reg_lock);
  for (int i = 0; i < g_player_count; i++) if (g_players[i]) mix_player(g_players[i], acc, frames);
  pthread_mutex_unlock(&g_reg_lock);
  for (int i = 0; i < frames * 2; i++) {
    int32_t v = acc[i];
    out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
  }
}

#ifdef __APPLE__
static AudioUnit g_unit = NULL;

static OSStatus render_cb(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts,
                          UInt32 bus, UInt32 frames, AudioBufferList *io) {
  (void)ref; (void)flags; (void)ts; (void)bus;
  int16_t *out = io->mBuffers[0].mData;
  if (g_paused) { memset(out, 0, io->mBuffers[0].mDataByteSize); return noErr; }
  mix_all(out, (int)frames);
  return noErr;
}

static void ensure_device(int rate) {
  if (g_unit) return;
  g_dev_rate = rate > 0 ? rate : 44100;
  AudioComponentDescription d = { kAudioUnitType_Output, kAudioUnitSubType_RemoteIO, kAudioUnitManufacturer_Apple, 0, 0 };
  AudioComponent comp = AudioComponentFindNext(NULL, &d);
  if (!comp || AudioComponentInstanceNew(comp, &g_unit) != noErr) { log_printf("audio: no RemoteIO unit"); g_unit = NULL; return; }
  AudioStreamBasicDescription fmt;
  memset(&fmt, 0, sizeof(fmt));
  fmt.mSampleRate = g_dev_rate;
  fmt.mFormatID = kAudioFormatLinearPCM;
  fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
  fmt.mBytesPerPacket = 4; fmt.mFramesPerPacket = 1; fmt.mBytesPerFrame = 4;
  fmt.mChannelsPerFrame = 2; fmt.mBitsPerChannel = 16;
  OSStatus st = AudioUnitSetProperty(g_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof(fmt));
  AURenderCallbackStruct cb = { render_cb, NULL };
  if (st == noErr) st = AudioUnitSetProperty(g_unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof(cb));
  if (st == noErr) st = AudioUnitInitialize(g_unit);
  if (st == noErr) st = AudioOutputUnitStart(g_unit);
  log_printf("audio: RemoteIO %d Hz stereo s16 -> %s (%d)", g_dev_rate, st == noErr ? "started" : "FAILED", (int)st);
}

void opensles_pause(int paused) {
  g_paused = paused;
  if (!g_unit) return;
  if (paused) AudioOutputUnitStop(g_unit); else AudioOutputUnitStart(g_unit);
}
#else
static void ensure_device(int rate) { g_dev_rate = rate; }
void opensles_pause(int paused) { g_paused = paused; }
#endif

void opensles_render_for_test(int16_t *out, int frames) { mix_all(out, frames); }

// --- buffer queue -----------------------------------------------------------
static SLresult bq_Enqueue(void *self, const void *buf, SLuint32 size) {
  Player *p = CONTAINER(self, Player, bq_vt);
  pthread_mutex_lock(&p->lock);
  int next = (p->q_tail + 1) % BQ_SLOTS;
  if (next == p->q_head) { pthread_mutex_unlock(&p->lock); return SL_RESULT_BUFFER_INSUFFICIENT; }
  p->q[p->q_tail].data = buf;
  p->q[p->q_tail].size = size;
  p->q_tail = next;
  pthread_mutex_unlock(&p->lock);
  return SL_RESULT_SUCCESS;
}
static SLresult bq_Clear(void *self) {
  Player *p = CONTAINER(self, Player, bq_vt);
  pthread_mutex_lock(&p->lock);
  p->q_head = p->q_tail = 0;
  p->cur = NULL; p->cur_pos = p->cur_size = 0;
  pthread_mutex_unlock(&p->lock);
  return SL_RESULT_SUCCESS;
}
typedef struct { SLuint32 count, index; } SLBufferQueueState;
static SLresult bq_GetState(void *self, void *pState) {
  Player *p = CONTAINER(self, Player, bq_vt);
  if (pState) {
    SLBufferQueueState *st = pState;
    pthread_mutex_lock(&p->lock);
    st->count = (SLuint32)((p->q_tail - p->q_head + BQ_SLOTS) % BQ_SLOTS) + (p->cur ? 1 : 0);
    st->index = (SLuint32)p->frames_played;
    pthread_mutex_unlock(&p->lock);
  }
  return SL_RESULT_SUCCESS;
}
static SLresult bq_RegisterCallback(void *self, slBufferQueueCallback cb, void *ctx) {
  Player *p = CONTAINER(self, Player, bq_vt);
  p->cb = cb; p->cb_ctx = ctx;
  return SL_RESULT_SUCCESS;
}
static const SLBufferQueueItf_ bq_vtable = { bq_Enqueue, bq_Clear, bq_GetState, bq_RegisterCallback };

// --- play -------------------------------------------------------------------
static SLresult play_SetPlayState(void *self, SLuint32 state) {
  Player *p = CONTAINER(self, Player, play_vt);
  p->playing = state == SL_PLAYSTATE_PLAYING;
  if (state == SL_PLAYSTATE_STOPPED) { pthread_mutex_lock(&p->lock); p->cur = NULL; p->q_head = p->q_tail = 0; pthread_mutex_unlock(&p->lock); }
  return SL_RESULT_SUCCESS;
}
static SLresult play_GetPlayState(void *self, SLuint32 *s) {
  Player *p = CONTAINER(self, Player, play_vt);
  if (s) *s = p->playing ? SL_PLAYSTATE_PLAYING : SL_PLAYSTATE_STOPPED;
  return SL_RESULT_SUCCESS;
}
static SLresult play_GetPosition(void *self, SLuint32 *ms) {
  Player *p = CONTAINER(self, Player, play_vt);
  if (ms) *ms = (SLuint32)(p->frames_played * 1000 / (uint64_t)(p->rate ? p->rate : 44100));
  return SL_RESULT_SUCCESS;
}
static SLresult ret_u32p(void *self, SLuint32 *p) { (void)self; if (p) *p = 0; return SL_RESULT_SUCCESS; }
static SLresult ok_u32(void *self, SLuint32 v) { (void)self; (void)v; return SL_RESULT_SUCCESS; }
static SLresult ok_void(void *self) { (void)self; return SL_RESULT_SUCCESS; }
static SLresult ok_cb(void *self, void *cb, void *ctx) { (void)self; (void)cb; (void)ctx; return SL_RESULT_SUCCESS; }
static const SLPlayItf_ play_vtable = {
  play_SetPlayState, play_GetPlayState, ret_u32p, play_GetPosition, ok_cb, ok_u32, ret_u32p,
  ok_u32, ok_void, ret_u32p, ok_u32, ret_u32p,
};

// --- volume (SLmillibel is a 16-bit argument: mask what we read) -------------
static SLresult vol_Set(void *self, SLint16_raw level) {
  Player *p = CONTAINER(self, Player, vol_vt);
  p->gain = mb_to_linear((int16_t)(level & 0xffff));
  return SL_RESULT_SUCCESS;
}
static SLresult vol_Get(void *self, SLmillibel *l) { (void)self; if (l) *l = 0; return SL_RESULT_SUCCESS; }
static SLresult vol_SetMute(void *self, SLboolean m) { Player *p = CONTAINER(self, Player, vol_vt); p->muted = (m & 0xff) != 0; return SL_RESULT_SUCCESS; }
static SLresult vol_GetMute(void *self, SLboolean *m) { Player *p = CONTAINER(self, Player, vol_vt); if (m) *m = (SLboolean)p->muted; return SL_RESULT_SUCCESS; }
static SLresult vol_okb(void *self, SLboolean b) { (void)self; (void)b; return SL_RESULT_SUCCESS; }
static SLresult vol_getb(void *self, SLboolean *b) { (void)self; if (b) *b = 0; return SL_RESULT_SUCCESS; }
static SLresult vol_setpos(void *self, SLint16_raw v) { (void)self; (void)v; return SL_RESULT_SUCCESS; }
static SLresult vol_getpos(void *self, int16_t *v) { (void)self; if (v) *v = 0; return SL_RESULT_SUCCESS; }
static const SLVolumeItf_ vol_vtable = { vol_Set, vol_Get, vol_Get, vol_SetMute, vol_GetMute, vol_okb, vol_getb, vol_setpos, vol_getpos };

// --- objects ----------------------------------------------------------------
static SLresult obj_Realize(void *s, SLboolean a) { (void)s; (void)a; return SL_RESULT_SUCCESS; }
static SLresult obj_GetState(void *s, SLuint32 *st) { (void)s; if (st) *st = SL_OBJECT_STATE_REALIZED; return SL_RESULT_SUCCESS; }
static SLresult obj_RegisterCallback(void *s, void *cb, void *c) { (void)s; (void)cb; (void)c; return SL_RESULT_SUCCESS; }
static void obj_Abort(void *s) { (void)s; }
static SLresult obj_SetPriority(void *s, SLint32 a, SLboolean b) { (void)s; (void)a; (void)b; return SL_RESULT_SUCCESS; }
static SLresult obj_GetPriority(void *s, SLint32 *a, SLboolean *b) { (void)s; if (a) *a = 0; if (b) *b = 0; return SL_RESULT_SUCCESS; }
static SLresult obj_SetLOC(void *s, SLint16_raw a, SLInterfaceID *b, SLboolean c) { (void)s; (void)a; (void)b; (void)c; return SL_RESULT_SUCCESS; }

static SLresult player_GetInterface(void *self, SLInterfaceID iid, void *out) {
  Player *p = CONTAINER(self, Player, obj_vt);
  if (!out) return SL_RESULT_PARAMETER_INVALID;
  if (iid == SL_IID_PLAY) *(void **)out = &p->play_vt;
  else if (iid == SL_IID_BUFFERQUEUE || iid == SL_IID_ANDROIDSIMPLEBUFFERQUEUE) *(void **)out = &p->bq_vt;
  else if (iid == SL_IID_VOLUME) *(void **)out = &p->vol_vt;
  else { *(void **)out = NULL; log_printf("OpenSL: player interface %p not supported", iid); return SL_RESULT_FEATURE_UNSUPPORTED; }
  return SL_RESULT_SUCCESS;
}
static void player_Destroy(void *self) {
  Player *p = CONTAINER(self, Player, obj_vt);
  pthread_mutex_lock(&g_reg_lock);
  for (int i = 0; i < g_player_count; i++) if (g_players[i] == p) g_players[i] = NULL;
  pthread_mutex_unlock(&g_reg_lock);
  pthread_mutex_destroy(&p->lock);
  free(p);
}
static SLresult mix_GetInterface(void *self, SLInterfaceID iid, void *out) {
  (void)self; (void)iid;
  if (out) *(void **)out = NULL;
  return SL_RESULT_FEATURE_UNSUPPORTED;
}
static void simple_Destroy(void *self) { free(self); }

static const SLObjectItf_ player_obj_vtable = { obj_Realize, obj_Realize, obj_GetState, player_GetInterface, obj_RegisterCallback, obj_Abort, player_Destroy, obj_SetPriority, obj_GetPriority, obj_SetLOC };
static const SLObjectItf_ mix_obj_vtable = { obj_Realize, obj_Realize, obj_GetState, mix_GetInterface, obj_RegisterCallback, obj_Abort, simple_Destroy, obj_SetPriority, obj_GetPriority, obj_SetLOC };

static SLresult eng_CreateAudioPlayer(void *self, SLObjectItf *pPlayer, SLDataSource *src, SLDataSink *snk,
                                      SLuint32 n, const SLInterfaceID *ids, const SLboolean *req) {
  (void)self; (void)snk; (void)n; (void)ids; (void)req;
  if (!pPlayer) return SL_RESULT_PARAMETER_INVALID;
  Player *p = calloc(1, sizeof(*p));
  if (!p) return SL_RESULT_PARAMETER_INVALID;
  p->obj_vt = &player_obj_vtable; p->play_vt = &play_vtable; p->bq_vt = &bq_vtable; p->vol_vt = &vol_vtable;
  p->gain = 1.0f; p->channels = 2; p->rate = 44100; p->bits = 16;
  pthread_mutex_init(&p->lock, NULL);
  if (src && src->pFormat) {
    const SLDataFormat_PCM *f = src->pFormat;
    if (f->formatType == 2 /* SL_DATAFORMAT_PCM */) {
      p->channels = f->numChannels ? (int)f->numChannels : 2;
      p->rate = f->samplesPerSec ? (int)(f->samplesPerSec / 1000) : 44100; // milliHz
      p->bits = f->bitsPerSample == 8 ? 8 : 16;
    } else {
      log_printf("OpenSL: data format type %u not supported (PCM only)", f->formatType);
    }
  }
  log_printf("OpenSL: CreateAudioPlayer %d Hz, %d ch, %d bit", p->rate, p->channels, p->bits);
  ensure_device(p->rate);
  pthread_mutex_lock(&g_reg_lock);
  int slot = -1;
  for (int i = 0; i < g_player_count; i++) if (!g_players[i]) { slot = i; break; }
  if (slot < 0 && g_player_count < MAX_PLAYERS) slot = g_player_count++;
  if (slot >= 0) g_players[slot] = p;
  pthread_mutex_unlock(&g_reg_lock);
  if (slot < 0) { free(p); return SL_RESULT_PARAMETER_INVALID; }
  *pPlayer = &p->obj_vt;
  return SL_RESULT_SUCCESS;
}
static SLresult eng_CreateOutputMix(void *self, SLObjectItf *pMix, SLuint32 n, const SLInterfaceID *ids, const SLboolean *req) {
  (void)self; (void)n; (void)ids; (void)req;
  OutputMix *m = calloc(1, sizeof(*m));
  if (!m) return SL_RESULT_PARAMETER_INVALID;
  m->obj_vt = &mix_obj_vtable;
  if (pMix) *pMix = &m->obj_vt;
  return SL_RESULT_SUCCESS;
}
static SLresult eng_unsupported(void) { return SL_RESULT_FEATURE_UNSUPPORTED; }
static const SLEngineItf_ engine_vtable = {
  (void *)eng_unsupported, (void *)eng_unsupported, eng_CreateAudioPlayer, (void *)eng_unsupported,
  (void *)eng_unsupported, (void *)eng_unsupported, (void *)eng_unsupported, eng_CreateOutputMix,
  (void *)eng_unsupported, (void *)eng_unsupported, (void *)eng_unsupported, (void *)eng_unsupported,
  (void *)eng_unsupported, (void *)eng_unsupported, (void *)eng_unsupported,
};
static SLresult engine_GetInterface(void *self, SLInterfaceID iid, void *out) {
  Engine *e = CONTAINER(self, Engine, obj_vt);
  if (!out) return SL_RESULT_PARAMETER_INVALID;
  if (iid == SL_IID_ENGINE) { *(void **)out = &e->eng_vt; return SL_RESULT_SUCCESS; }
  *(void **)out = NULL;
  return SL_RESULT_FEATURE_UNSUPPORTED;
}
static const SLObjectItf_ engine_obj_vtable = { obj_Realize, obj_Realize, obj_GetState, engine_GetInterface, obj_RegisterCallback, obj_Abort, simple_Destroy, obj_SetPriority, obj_GetPriority, obj_SetLOC };

static SLresult slCreateEngine_fake(SLObjectItf *pEngine, SLuint32 n, const void *opts, SLuint32 ni, const SLInterfaceID *ids, const SLboolean *req) {
  (void)n; (void)opts; (void)ni; (void)ids; (void)req;
  pthread_once(&g_once, init_locks);
  if (!pEngine) return SL_RESULT_PARAMETER_INVALID;
  Engine *e = calloc(1, sizeof(*e));
  if (!e) return SL_RESULT_PARAMETER_INVALID;
  e->obj_vt = &engine_obj_vtable;
  e->eng_vt = &engine_vtable;
  *pEngine = &e->obj_vt;
  log_printf("OpenSL: slCreateEngine");
  return SL_RESULT_SUCCESS;
}

void opensles_init(void) { pthread_once(&g_once, init_locks); }

#define E(name, sym) { name, (uintptr_t)&(sym) }
const DynLibFunction sles_table[] = {
  E("slCreateEngine", slCreateEngine_fake),
  E("SL_IID_NULL", SL_IID_NULL), E("SL_IID_OBJECT", SL_IID_OBJECT), E("SL_IID_ENGINE", SL_IID_ENGINE),
  E("SL_IID_ENGINECAPABILITIES", SL_IID_ENGINECAPABILITIES), E("SL_IID_OUTPUTMIX", SL_IID_OUTPUTMIX),
  E("SL_IID_PLAY", SL_IID_PLAY), E("SL_IID_BUFFERQUEUE", SL_IID_BUFFERQUEUE),
  E("SL_IID_ANDROIDSIMPLEBUFFERQUEUE", SL_IID_ANDROIDSIMPLEBUFFERQUEUE), E("SL_IID_VOLUME", SL_IID_VOLUME),
  E("SL_IID_PREFETCHSTATUS", SL_IID_PREFETCHSTATUS), E("SL_IID_SEEK", SL_IID_SEEK),
  E("SL_IID_PLAYBACKRATE", SL_IID_PLAYBACKRATE), E("SL_IID_EFFECTSEND", SL_IID_EFFECTSEND),
  E("SL_IID_ANDROIDCONFIGURATION", SL_IID_ANDROIDCONFIGURATION), E("SL_IID_ANDROIDEFFECT", SL_IID_ANDROIDEFFECT),
  E("SL_IID_ANDROIDEFFECTSEND", SL_IID_ANDROIDEFFECTSEND), E("SL_IID_ENVIRONMENTALREVERB", SL_IID_ENVIRONMENTALREVERB),
  E("SL_IID_PRESETREVERB", SL_IID_PRESETREVERB), E("SL_IID_EQUALIZER", SL_IID_EQUALIZER),
  E("SL_IID_BASSBOOST", SL_IID_BASSBOOST), E("SL_IID_VIRTUALIZER", SL_IID_VIRTUALIZER),
  E("SL_IID_MUTESOLO", SL_IID_MUTESOLO), E("SL_IID_METADATAEXTRACTION", SL_IID_METADATAEXTRACTION),
  E("SL_IID_DYNAMICINTERFACEMANAGEMENT", SL_IID_DYNAMICINTERFACEMANAGEMENT), E("SL_IID_RECORD", SL_IID_RECORD),
  E("SL_IID_AUDIOIODEVICECAPABILITIES", SL_IID_AUDIOIODEVICECAPABILITIES), E("SL_IID_DEVICEVOLUME", SL_IID_DEVICEVOLUME),
  E("SL_IID_PITCH", SL_IID_PITCH), E("SL_IID_RATEPITCH", SL_IID_RATEPITCH), E("SL_IID_THREADSYNC", SL_IID_THREADSYNC),
};
const size_t sles_count = sizeof(sles_table) / sizeof(sles_table[0]);
