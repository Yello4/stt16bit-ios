/* log.h -- Documents/log.txt logging, step markers and crash handler
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 */
#ifndef STT_LOG_H
#define STT_LOG_H

#include <stdint.h>
#include <stddef.h>

// Open <dir>/log.txt for writing, after renaming an existing log.txt to
// log-previous.txt. Safe to call once, early, from the main thread.
void log_init(const char *dir);

// printf-style line logger (thread safe, flushed to disk on every call so the
// last lines survive a crash). A newline is added if missing.
void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// "[step N] ..." marker; the crash report repeats the last step reached.
void log_step(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Raw text append (no prefix, no formatting) -- used by the libc stdio shims.
void log_raw(const char *text, size_t len);

// Path of the current log file (for messages shown to the user).
const char *log_path(void);

// ---- crash reporting ----

// A loaded module, so a crash PC can be printed as "libyoyo.so+0x1234".
void crash_register_module(const char *name, uintptr_t base, size_t size);

// An import we could not resolve. Its GOT slot is filled with a poison value
// (crash_poison_value(idx)) so a call or load through it faults at a
// recognisable address; the crash handler then prints the import's name.
uint64_t crash_register_poison(const char *module, const char *symbol, uint64_t r_offset);

// Install SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGABRT/SIGTRAP handlers (process
// wide) and an alternate signal stack for the calling thread.
void crash_install_handlers(void);

// Give the calling thread its own alternate signal stack, so a stack overflow
// on that thread can still be reported. Call at the start of every thread we
// create that runs game code.
void crash_thread_init(void);

// While > 0, a SIGSEGV/SIGBUS/SIGILL inside a probe longjmps back instead of
// being reported (used by the JIT self-test). Implemented in log.c.
#include <setjmp.h>
extern volatile int crash_probe_active;
extern sigjmp_buf crash_probe_jmp;

// Hook for jit.c: return 1 if the trap at `pc` was a JIT request brk that no
// debugger handled (the handler then skips it and sets x0 = 0).
typedef int (*crash_trap_hook_fn)(uintptr_t pc);
void crash_set_trap_hook(crash_trap_hook_fn fn);

// Last step text (also used by the UI for error messages).
const char *log_last_step(void);

#endif
