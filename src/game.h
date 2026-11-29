/* game.h -- game thread, frame loop and input hand-off (game.c)
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE. */
#ifndef STT_GAME_H
#define STT_GAME_H
#include <stdint.h>
#include "jit.h"

enum {
  PAD_A = 1 << 0, PAD_B = 1 << 1, PAD_X = 1 << 2, PAD_Y = 1 << 3,
  PAD_L1 = 1 << 4, PAD_R1 = 1 << 5, PAD_L2 = 1 << 6, PAD_R2 = 1 << 7,
  PAD_START = 1 << 8, PAD_SELECT = 1 << 9, PAD_L3 = 1 << 10, PAD_R3 = 1 << 11,
  PAD_UP = 1 << 12, PAD_DOWN = 1 << 13, PAD_LEFT = 1 << 14, PAD_RIGHT = 1 << 15,
};

typedef struct {
  int connected;
  uint32_t buttons;
  float lx, ly, rx, ry; // -1..1, y down positive
} GamepadState;

typedef struct {
  void *layer;            // CAEAGLLayer *
  char game_dir[1024];    // holds lib/ and assets/ extracted from the APK
  char save_dir[1024];    // Documents/save
  char apk_path[1024];
  char device_name[64];
  jit_mode jit;
  void (*on_status)(const char *text);
  void (*on_error)(const char *title, const char *message);
  void (*on_started)(void);
  void (*on_quit)(void);
} GameConfig;

int  game_start(const GameConfig *cfg);  // spawns the 16 MB game thread
void game_signal_frame(void);            // CADisplayLink tick
void game_set_paused(int paused);
int  game_is_running(void);
// Android MotionEvent actions: 0 down, 1 up, 2 move. x/y in drawable pixels.
void game_push_touch(int action, int id, float x, float y);
void game_set_gamepad(const GamepadState *s);
#endif
