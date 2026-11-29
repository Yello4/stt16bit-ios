/* jit.h -- getting executable memory on iOS
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 *
 * Two paths:
 *  - classic (iOS before 26, or devices without TXM): once a debugger has
 *    attached (StikDebug / SideStore "Enable JIT"), the process is marked
 *    CS_DEBUGGED and may turn its own RW pages into RX with mprotect.
 *  - TXM (iOS 26+ on newer devices): CS_DEBUGGED alone is not enough. While
 *    StikDebug's universal.js script stays attached, the app asks it to
 *    prepare each executable region with `brk #0xf00d` (x16 = 1), writes the
 *    code through a second RW mapping, then detaches it (x16 = 0).
 */
#ifndef STT_JIT_H
#define STT_JIT_H

#include <stddef.h>

typedef enum { JIT_NONE = 0, JIT_CLASSIC = 1, JIT_TXM = 2 } jit_mode;

typedef struct {
  int cs_debugged;     // debugger has attached at least once
  int traced;          // a debugger is attached right now (P_TRACED)
  int txm;             // 1 = TXM present, 0 = absent, -1 = unknown
  int ios_major, ios_minor;
  int get_task_allow;  // 1 yes, 0 no, -1 unknown
  char os_version[32];
  char machine[32];
} jit_status;

void jit_query(jit_status *st);

// Decide how to proceed. Returns JIT_NONE when JIT is not usable yet and
// writes a short reason to `why`. `override` is "auto", "classic" or "txm".
jit_mode jit_choose(const jit_status *st, const char *override, char *why, size_t why_len);

int  jit_begin(jit_mode mode);                       // 0 = ok
int  jit_make_exec(void *addr, size_t len, void *ctx); // so_exec_fn
int  jit_selftest(void);                             // 1 = generated code ran
int  jit_end(void);                                  // TXM: detach the script
const char *jit_mode_name(jit_mode m);
size_t jit_page_size(void);

// StikDebug URL for this process (script-name only when TXM is in play)
void jit_stikdebug_url(char *out, size_t n, const char *bundle_id, int with_script);

#endif
