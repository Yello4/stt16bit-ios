/* apk_extract.h -- pull libyoyo.so, libc++_shared.so and assets/ out of the
 * user's APK (a zip file) with miniz.
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE. */
#ifndef STT_APK_EXTRACT_H
#define STT_APK_EXTRACT_H
#include <stddef.h>

typedef void (*apk_progress_fn)(void *ctx, int done, int total);

// 1 if game_dir already holds files extracted from this exact APK
int apk_is_extracted(const char *apk_path, const char *game_dir);

// Extract into game_dir/lib/ and game_dir/assets/. Returns 0 on success, else
// writes a human-readable reason into err.
int apk_extract(const char *apk_path, const char *game_dir, apk_progress_fn cb, void *ctx, char *err, size_t errn);

// Find the newest *.apk in dir; 1 if found (path written to out)
int apk_find(const char *dir, char *out, size_t n);
#endif
