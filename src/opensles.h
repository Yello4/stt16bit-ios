/* opensles.h -- OpenSL ES subset over RemoteIO (see opensles.c)
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE. */
#ifndef STT_OPENSLES_H
#define STT_OPENSLES_H
#include <stdint.h>
void opensles_init(void);
void opensles_pause(int paused);           // app background / foreground
void opensles_render_for_test(int16_t *out, int frames);
#endif
