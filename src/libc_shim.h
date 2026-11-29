/* libc_shim.h -- bionic libc shims (see libc_shim.c, pthread_shim.c)
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 */
#ifndef STT_LIBC_SHIM_H
#define STT_LIBC_SHIM_H

#include <stddef.h>
#include <stdint.h>
#include "so_util.h"

void shim_set_paths(const char *save_dir, const char *game_dir);
const char *shim_save_dir(void);
void libc_shim_init(void);

extern const DynLibFunction libc_shim_table[];
extern const size_t libc_shim_count;
extern const DynLibFunction pthread_shim_table[];
extern const size_t pthread_shim_count;

// pthread_create wrapper hook: every thread the game starts gets an alternate
// signal stack (crash reports) before running game code.
void pthread_shim_init(void);

// Look up a name the way the loader does (shim tables, loaded modules, GL/EGL)
uintptr_t imports_lookup(const char *name);

// abi_tramp.S entry points (Android variadic -> C)
#define TRAMP(n) extern char n[];
TRAMP(tramp_printf) TRAMP(tramp_fprintf) TRAMP(tramp_sprintf) TRAMP(tramp_snprintf)
TRAMP(tramp_asprintf) TRAMP(tramp_dprintf) TRAMP(tramp_swprintf) TRAMP(tramp_sscanf)
TRAMP(tramp_fscanf) TRAMP(tramp_syslog) TRAMP(tramp_android_log_print)
TRAMP(tramp_android_log_assert) TRAMP(tramp_snprintf_chk) TRAMP(tramp_sprintf_chk)
#undef TRAMP

#endif
