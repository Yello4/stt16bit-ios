/* test_sles.c -- drives the OpenSL ES shim like a buffer-queue audio engine
 * and checks the software mixer output. Copyright (c) 2026 Yello4. MIT. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/opensles.h"
#include "../src/so_util.h"
#include "../src/log.h"

extern const DynLibFunction sles_table[]; extern const size_t sles_count;
static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void *find(const char *n) { for (size_t i = 0; i < sles_count; i++) if (!strcmp(sles_table[i].symbol, n)) return (void *)sles_table[i].func; return NULL; }

#pragma clang diagnostic ignored "-Wdeprecated-non-prototype"
typedef uint32_t (*Fn)(); // OpenSL methods take varying arguments; fine on AAPCS64
static int callbacks = 0;
static int16_t buf2[64];
static void *g_bq;
static void bq_cb(void *bq, void *ctx) {
  (void)ctx; callbacks++;
  if (callbacks == 1) { // enqueue a second buffer from inside the callback, like games do
    void ***itf = bq;
    ((uint32_t (*)(void *, const void *, uint32_t))(*itf)[0])(bq, buf2, sizeof(buf2));
  }
}

int main(void) {
  log_init(".");
  uint32_t (*create)(void **, uint32_t, const void *, uint32_t, const void *, const void *) = find("slCreateEngine");
  void *IID_ENGINE = *(void **)find("SL_IID_ENGINE");
  void *IID_PLAY = *(void **)find("SL_IID_PLAY");
  void *IID_BQ = *(void **)find("SL_IID_ANDROIDSIMPLEBUFFERQUEUE");
  void *IID_VOL = *(void **)find("SL_IID_VOLUME");
  CHECK(create && IID_ENGINE && IID_PLAY && IID_BQ);
  void **engObj = NULL;
  CHECK(create((void **)&engObj, 0, NULL, 0, NULL, NULL) == 0);
  void ***eo = (void ***)engObj;
  ((Fn)(*eo)[0])(eo, 0); // Realize
  void ***eng = NULL;
  CHECK(((Fn)(*eo)[3])(eo, IID_ENGINE, &eng) == 0); // GetInterface

  uint32_t locator[2] = { 0x800007BD, 2 };              // Android simple buffer queue, 2 buffers
  uint32_t fmt[7] = { 2, 2, 44100000, 16, 16, 3, 2 };   // PCM, stereo, 44.1 kHz (milliHz), 16-bit
  void *src[2] = { locator, fmt };
  void *snk[2] = { NULL, NULL };
  void ***player = NULL;
  CHECK(((Fn)(*eng)[2])(eng, &player, src, snk, 0, NULL, NULL) == 0); // CreateAudioPlayer
  void ***play = NULL, ***bq = NULL, ***vol = NULL;
  CHECK(((Fn)(*player)[3])(player, IID_PLAY, &play) == 0);
  CHECK(((Fn)(*player)[3])(player, IID_BQ, &bq) == 0);
  CHECK(((Fn)(*player)[3])(player, IID_VOL, &vol) == 0);
  g_bq = bq;
  ((Fn)(*bq)[3])(bq, bq_cb, NULL); // RegisterCallback
  static int16_t buf1[64];
  for (int i = 0; i < 64; i++) { buf1[i] = (int16_t)(i * 100); buf2[i] = (int16_t)(-i * 10); }
  CHECK(((Fn)(*bq)[0])(bq, buf1, sizeof(buf1)) == 0); // Enqueue 32 stereo frames
  ((Fn)(*play)[0])(play, 3); // SL_PLAYSTATE_PLAYING

  int16_t out[2 * 80];
  memset(out, 0x55, sizeof(out));
  opensles_render_for_test(out, 80);
  CHECK(memcmp(out, buf1, sizeof(buf1)) == 0);          // first buffer passes through bit-exact
  CHECK(memcmp(out + 64, buf2, sizeof(buf2)) == 0);     // second buffer queued from the callback
  CHECK(callbacks >= 1);
  CHECK(out[2 * 79] == 0 && out[2 * 79 + 1] == 0);     // underrun -> silence

  // volume: -600 mB (about half amplitude), passed with garbage in the upper bits
  ((uint32_t (*)(void *, uint32_t))(*vol)[0])(vol, 0xABCD0000u | (uint16_t)(int16_t)-600);
  CHECK(((Fn)(*bq)[0])(bq, buf1, sizeof(buf1)) == 0);
  opensles_render_for_test(out, 32);
  CHECK(out[2 * 10] > 950 && out[2 * 10] < 1050);      // buf1[20] = 2000, times 0.501

  ((void (*)(void *))(*player)[6])(player); // Destroy
  printf("test_sles: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
