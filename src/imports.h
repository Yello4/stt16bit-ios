/* imports.h -- the import table the game's .so files are linked against
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 */
#ifndef STT_IMPORTS_H
#define STT_IMPORTS_H

#include <stddef.h>
#include <stdint.h>
#include "so_util.h"

// per-area tables (defined in their own files)
extern const DynLibFunction asset_table[];   extern const size_t asset_count;
extern const DynLibFunction sles_table[];    extern const size_t sles_count;
extern const DynLibFunction gles_table[];    extern const size_t gles_count;

// GL/EGL names not in gles_table: dlsym into OpenGLES (with OES/EXT
// suffix fallbacks). Returns 0 if unknown.
uintptr_t gles_lookup_dynamic(const char *name);

void imports_build(void);           // merge + sort all tables (call once)
int imports_link(so_module *mod);   // so_resolve() with our tables
uintptr_t imports_lookup(const char *name);

#endif
