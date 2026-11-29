/* gles_shim.h -- EAGL-backed "window surface" for the game (gles_shim.m)
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE. */
#ifndef STT_GLES_SHIM_H
#define STT_GLES_SHIM_H
int  gles_init(void *cae_agl_layer); // on the game thread; 1 = ok
void gles_resize(void);
void gles_present(void);
void gles_make_current(void);
int  gles_width(void);
int  gles_height(void);
#endif
