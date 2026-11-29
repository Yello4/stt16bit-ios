/* game.c -- boots libyoyo.so on a dedicated thread and runs its frame loop
 *
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx main.c: GameMaker entry
 *   points, input mapping)
 * Copyright (c) 2026 Yello4 (iOS port)
 * This software may be modified and distributed under the terms of the MIT
 * license. See LICENSE and THIRD_PARTY_NOTICES.md.
 *
 * Order of operations (each one is a [step] line in log.txt):
 *   EAGL context -> JIT check + self-test -> load libc++_shared.so and
 *   libyoyo.so -> relocate -> link imports -> patch TPIDR_EL0 -> make code
 *   executable (classic or TXM) -> JIT detach -> static constructors ->
 *   JNI_OnLoad -> RunnerJNILib.Startup -> Process() every display frame.
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include "asset.h"
#include "game.h"
#include "gles_shim.h"
#include "imports.h"
#include "jit.h"
#include "jni_fake.h"
#include "libc_shim.h"
#include "log.h"
#include "opensles.h"
#include "so_util.h"

static GameConfig g_cfg;
static so_module g_cpp, g_yoyo;
static pthread_t g_thread;
static volatile int g_running = 0, g_paused = 0, g_pause_changed = 0;
static pthread_mutex_t g_frame_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_frame_cond = PTHREAD_COND_INITIALIZER;
static int g_frame_pending = 0;

// ---- input queue (filled on the main thread, drained on the game thread) ----
#define MAX_TOUCH_EVENTS 256
typedef struct { int action, id; float x, y; } TouchEv;
static TouchEv g_touch[MAX_TOUCH_EVENTS];
static int g_touch_n = 0;
static GamepadState g_pad, g_pad_prev;
static pthread_mutex_t g_input_lock = PTHREAD_MUTEX_INITIALIZER;

void game_push_touch(int action, int id, float x, float y) {
  pthread_mutex_lock(&g_input_lock);
  if (g_touch_n < MAX_TOUCH_EVENTS) g_touch[g_touch_n++] = (TouchEv){ action, id, x, y };
  pthread_mutex_unlock(&g_input_lock);
}
void game_set_gamepad(const GamepadState *s) {
  pthread_mutex_lock(&g_input_lock);
  g_pad = *s;
  pthread_mutex_unlock(&g_input_lock);
}
void game_signal_frame(void) {
  pthread_mutex_lock(&g_frame_lock);
  g_frame_pending = 1;
  pthread_cond_signal(&g_frame_cond);
  pthread_mutex_unlock(&g_frame_lock);
}
void game_set_paused(int paused) { if (paused != g_paused) { g_paused = paused; g_pause_changed = 1; game_signal_frame(); } }
int game_is_running(void) { return g_running; }

// ---- engine entry points (exported by libyoyo.so) ----
typedef void *Env;
static int  (*e_JNI_OnLoad)(void *vm, void *reserved);
static void (*e_Startup)(Env, void *, void *apk, void *save, void *store, int sdk, int amazon);
static int  (*e_Process)(Env, void *, int w, int h, float ax, float ay, float az, int orient, int type, float hz);
static void (*e_TouchEvent)(Env, void *, int action, int id, float x, float y);
static void (*e_KeyEvent)(Env, void *, int action, int key, int unicode, int source);
static void (*e_onGPKeyDown)(Env, void *, int dev, int key);
static void (*e_onGPKeyUp)(Env, void *, int dev, int key);
static void (*e_onGPNativeAxis)(Env, void *, int dev, int axis, float v);
static void (*e_onGPNativeHat)(Env, void *, int dev, int hat, float x, float y);
static void (*e_Pause)(Env, void *, int);
static void (*e_Resume)(Env, void *, int);
static void *thiz;

#define JNI_PREFIX "Java_com_yoyogames_runner_RunnerJNILib_"
static void *entry(const char *name, int required) {
  char full[160];
  snprintf(full, sizeof(full), JNI_PREFIX "%s", name);
  void *p = (void *)so_symbol(&g_yoyo, full);
  log_printf("entry %s -> %p%s", name, p, (!p && required) ? "  (MISSING!)" : "");
  return p;
}

static void fail(const char *title, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void fail(const char *title, const char *fmt, ...) {
  char msg[1024];
  va_list va;
  va_start(va, fmt);
  vsnprintf(msg, sizeof(msg), fmt, va);
  va_end(va);
  log_printf("FATAL: %s: %s", title, msg);
  if (g_cfg.on_error) g_cfg.on_error(title, msg);
}

static void status(const char *s) {
  log_step("%s", s);
  if (g_cfg.on_status) g_cfg.on_status(s);
}

// ---- input mapping (from the Switch port: gamepad keys + keyboard keys) ----
typedef struct { uint32_t bit; int gp_key, kb_key, unicode; } KeyMap;
static const KeyMap keymap[] = {
  { PAD_A, 96, 54, 90 },      { PAD_B, 97, 52, 88 },     { PAD_X, 99, 31, 67 },  { PAD_Y, 100, 62, 32 },
  { PAD_L1, 102, 0, 0 },      { PAD_R1, 103, 0, 0 },     { PAD_L2, 104, 0, 0 },  { PAD_R2, 105, 0, 0 },
  { PAD_START, 108, 66, 13 }, { PAD_SELECT, 109, 111, 0 }, { PAD_L3, 106, 0, 0 }, { PAD_R3, 107, 0, 0 },
  { PAD_UP, 19, 19, 0 },      { PAD_DOWN, 20, 20, 0 },   { PAD_LEFT, 21, 21, 0 }, { PAD_RIGHT, 22, 22, 0 },
};

static void deliver_input(void) {
  TouchEv ev[MAX_TOUCH_EVENTS];
  int n;
  GamepadState pad;
  pthread_mutex_lock(&g_input_lock);
  n = g_touch_n;
  memcpy(ev, g_touch, (size_t)n * sizeof(TouchEv));
  g_touch_n = 0;
  pad = g_pad;
  pthread_mutex_unlock(&g_input_lock);

  for (int i = 0; i < n; i++) if (e_TouchEvent) e_TouchEvent(fake_env, thiz, ev[i].action, ev[i].id, ev[i].x, ev[i].y);

  if (!pad.connected && !g_pad_prev.connected) return;
  uint32_t b = pad.buttons;
  // left stick also drives the d-pad (2D platformer)
  if (pad.lx < -0.5f) b |= PAD_LEFT;
  if (pad.lx > 0.5f) b |= PAD_RIGHT;
  if (pad.ly < -0.5f) b |= PAD_UP;
  if (pad.ly > 0.5f) b |= PAD_DOWN;
  uint32_t changed = b ^ g_pad_prev.buttons;
  for (unsigned i = 0; i < sizeof(keymap) / sizeof(keymap[0]); i++) {
    if (!(changed & keymap[i].bit)) continue;
    int down = (b & keymap[i].bit) != 0;
    if (jni_gamepad_added) {
      if (down && e_onGPKeyDown) e_onGPKeyDown(fake_env, thiz, 0, keymap[i].gp_key);
      if (!down && e_onGPKeyUp) e_onGPKeyUp(fake_env, thiz, 0, keymap[i].gp_key);
    }
    if (keymap[i].kb_key && e_KeyEvent) e_KeyEvent(fake_env, thiz, down ? 0 : 1, keymap[i].kb_key, keymap[i].unicode, 0x101);
  }
  if (jni_gamepad_added) {
    float hx = (b & PAD_LEFT) ? -1.f : (b & PAD_RIGHT) ? 1.f : 0.f;
    float hy = (b & PAD_UP) ? -1.f : (b & PAD_DOWN) ? 1.f : 0.f;
    uint32_t prevb = g_pad_prev.buttons;
    float phx = (prevb & PAD_LEFT) ? -1.f : (prevb & PAD_RIGHT) ? 1.f : 0.f;
    float phy = (prevb & PAD_UP) ? -1.f : (prevb & PAD_DOWN) ? 1.f : 0.f;
    if ((hx != phx || hy != phy) && e_onGPNativeHat) e_onGPNativeHat(fake_env, thiz, 0, 0, hx, hy);
    float axes[4] = { pad.lx, pad.ly, pad.rx, pad.ry }, prev[4] = { g_pad_prev.lx, g_pad_prev.ly, g_pad_prev.rx, g_pad_prev.ry };
    for (int i = 0; i < 4; i++) {
      float v = (axes[i] > -0.15f && axes[i] < 0.15f) ? 0.f : axes[i];
      float pv = (prev[i] > -0.15f && prev[i] < 0.15f) ? 0.f : prev[i];
      if (v != pv && e_onGPNativeAxis) e_onGPNativeAxis(fake_env, thiz, 0, i, v);
    }
  }
  g_pad_prev = pad;
  g_pad_prev.buttons = b; // remember the synthesized d-pad too, for diffing
}

// ---- boot ----
static int load_modules(jit_mode mode) {
  char cpp_path[1200], yoyo_path[1200];
  snprintf(cpp_path, sizeof(cpp_path), "%s/lib/libc++_shared.so", g_cfg.game_dir);
  snprintf(yoyo_path, sizeof(yoyo_path), "%s/lib/libyoyo.so", g_cfg.game_dir);
  const size_t ps = jit_page_size();

  status("Loading libc++_shared.so");
  if (so_load(&g_cpp, cpp_path, ps) != 0) { fail("Could not load the game", "libc++_shared.so could not be loaded (see log.txt)."); return 0; }
  status("Loading libyoyo.so");
  if (so_load(&g_yoyo, yoyo_path, ps) != 0) { fail("Could not load the game", "libyoyo.so could not be loaded (see log.txt)."); return 0; }

  status("Relocating");
  if (so_relocate(&g_cpp) != 0 || so_relocate(&g_yoyo) != 0)
    log_printf("warning: some relocations were not understood; continuing");
  status("Linking imports");
  imports_link(&g_cpp);
  imports_link(&g_yoyo);

  status("Resolving engine entry points");
  e_JNI_OnLoad = (void *)so_symbol(&g_yoyo, "JNI_OnLoad");
  e_Startup = entry("Startup", 1);
  e_Process = entry("Process", 1);
  e_TouchEvent = entry("TouchEvent", 0);
  e_KeyEvent = entry("KeyEvent", 0);
  e_onGPKeyDown = entry("onGPKeyDown", 0);
  e_onGPKeyUp = entry("onGPKeyUp", 0);
  e_onGPNativeAxis = entry("onGPNativeAxis", 0);
  e_onGPNativeHat = entry("onGPNativeHat", 0);
  e_Pause = entry("Pause", 0);
  e_Resume = entry("Resume", 0);
  jni_onGPDeviceAdded = entry("onGPDeviceAdded", 0);
  jni_onGamepadChange = entry("onGamepadChange", 0);
  jni_dsMapCreate = entry("dsMapCreate", 0);
  jni_dsMapAddString = entry("dsMapAddString", 0);
  jni_dsMapAddInt = entry("dsMapAddInt", 0);
  if (!e_Startup || !e_Process) {
    fail("Wrong game files", "libyoyo.so does not look like a GameMaker runner (Startup/Process missing).");
    return 0;
  }

  status("Patching TPIDR_EL0 reads (stack protector)");
  so_patch_tpidr(&g_cpp);
  so_patch_tpidr(&g_yoyo);

  status(mode == JIT_TXM ? "Making code executable (iOS 26 / StikDebug script)" : "Making code executable");
  if (so_finalize(&g_cpp, jit_make_exec, NULL) != 0 || so_finalize(&g_yoyo, jit_make_exec, NULL) != 0) {
    jit_end();
    fail("JIT failed", "The game code could not be made executable. Make sure JIT is enabled with StikDebug "
                       "(on iOS 26: with the universal.js script) and try again.");
    return 0;
  }
  jit_end();
  so_flush_icache(&g_cpp);
  so_flush_icache(&g_yoyo);
  return 1;
}

static void *game_main(void *arg) {
  (void)arg;
  crash_thread_init();
  pthread_setname_np("game");
  status("Game thread started (16 MB stack)");

  status("Creating OpenGL ES context");
  if (!gles_init(g_cfg.layer)) { fail("Graphics error", "Could not create the OpenGL ES drawing surface."); return NULL; }

  imports_build();
  libc_shim_init();
  opensles_init();
  jni_init();
  jni_set_screen_size(gles_width(), gles_height());
  char save_dir[1200];
  snprintf(save_dir, sizeof(save_dir), "%s", g_cfg.save_dir);
  mkdir(save_dir, 0755);
  shim_set_paths(save_dir, g_cfg.game_dir);
  jni_set_paths(save_dir);
  jni_set_device_name(g_cfg.device_name);
  char assets[1200];
  snprintf(assets, sizeof(assets), "%s/assets", g_cfg.game_dir);
  asset_set_root(assets);

  status("Checking JIT");
  if (jit_begin(g_cfg.jit) != 0) { fail("JIT is off", "JIT is not enabled."); return NULL; }
  if (!jit_selftest()) {
    jit_end();
    fail("JIT test failed", "JIT looked enabled, but running generated code failed. Close the app, enable JIT "
                            "again with StikDebug (iOS 26: pick universal.js) and reopen it.");
    return NULL;
  }
  if (!load_modules(g_cfg.jit)) return NULL;

  status("Running static constructors (libc++_shared.so)");
  so_run_init(&g_cpp);
  status("Running static constructors (libyoyo.so)");
  so_run_init(&g_yoyo);

  thiz = jni_make_object("com/yoyogames/runner/RunnerActivity");
  if (e_JNI_OnLoad) { status("Calling JNI_OnLoad"); e_JNI_OnLoad(fake_vm, NULL); }

  char save_slash[1300];
  snprintf(save_slash, sizeof(save_slash), "%s/", save_dir);
  status("Calling RunnerJNILib.Startup");
  log_printf("apk=%s save=%s", g_cfg.apk_path, save_slash);
  e_Startup(fake_env, thiz, jni_make_string(g_cfg.apk_path), jni_make_string(save_slash),
            jni_make_string(save_slash), 29, 0);
  status("Startup returned; entering the frame loop");
  if (g_cfg.on_started) g_cfg.on_started();

  g_running = 1;
  unsigned long frame = 0;
  while (!jni_quit_requested) {
    pthread_mutex_lock(&g_frame_lock);
    while (!g_frame_pending) pthread_cond_wait(&g_frame_cond, &g_frame_lock);
    g_frame_pending = 0;
    pthread_mutex_unlock(&g_frame_lock);

    if (g_pause_changed) {
      g_pause_changed = 0;
      if (g_paused) { if (e_Pause) e_Pause(fake_env, thiz, 0); opensles_pause(1); log_printf("paused"); }
      else { if (e_Resume) e_Resume(fake_env, thiz, 0); opensles_pause(0); log_printf("resumed"); }
    }
    if (g_paused) continue;

    deliver_input();
    if (frame == 0) log_step("first Process() frame (%dx%d)", gles_width(), gles_height());
    e_Process(fake_env, thiz, gles_width(), gles_height(), 0.f, 0.f, 0.f, 0, 0, 60.f);
    gles_present();
    if (frame == 0) log_step("first frame presented");
    if (frame == 600) log_printf("10 seconds of frames rendered");
    frame++;
  }
  log_printf("game loop ended (quit requested)");
  g_running = 0;
  if (g_cfg.on_quit) g_cfg.on_quit();
  return NULL;
}

int game_start(const GameConfig *cfg) {
  g_cfg = *cfg;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 16u * 1024 * 1024);
  int r = pthread_create(&g_thread, &a, game_main, NULL);
  pthread_attr_destroy(&a);
  if (r) log_printf("could not start the game thread (%d)", r);
  return r == 0;
}
