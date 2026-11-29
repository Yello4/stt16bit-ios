/* log.c -- Documents/log.txt logging, step markers and crash handler
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 *
 * Everything the crash handler does is async-signal-safe: it formats numbers
 * by hand and writes with write(2) to the already-open log descriptor.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/time.h>
#include <setjmp.h>
#ifdef __APPLE__
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

#include "log.h"

static int g_log_fd = -1;
static char g_log_path[1024];
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_last_step[256] = "(none)";
static int g_step_no = 0;
static struct timeval g_t0;

volatile int crash_probe_active = 0;
sigjmp_buf crash_probe_jmp;
static crash_trap_hook_fn g_trap_hook = NULL;

void crash_set_trap_hook(crash_trap_hook_fn fn) { g_trap_hook = fn; }
const char *log_path(void) { return g_log_path; }
const char *log_last_step(void) { return g_last_step; }

void log_init(const char *dir) {
  char prev[1024];
  gettimeofday(&g_t0, NULL);
  snprintf(g_log_path, sizeof(g_log_path), "%s/log.txt", dir);
  snprintf(prev, sizeof(prev), "%s/log-previous.txt", dir);
  unlink(prev);
  rename(g_log_path, prev); // ok if it does not exist
  g_log_fd = open(g_log_path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
  time_t now = time(NULL);
  char tbuf[64];
  strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", localtime(&now));
  log_printf("STT16 iOS loader log, started %s", tbuf);
}

static void write_all(int fd, const char *p, size_t n) {
  while (n > 0) {
    ssize_t w = write(fd, p, n);
    if (w <= 0) { if (w < 0 && errno == EINTR) continue; return; }
    p += w; n -= (size_t)w;
  }
}

void log_raw(const char *text, size_t len) {
  if (g_log_fd < 0 || !text) return;
  pthread_mutex_lock(&g_log_lock);
  write_all(g_log_fd, text, len);
  pthread_mutex_unlock(&g_log_lock);
}

static void log_vline(const char *prefix, const char *fmt, va_list va) {
  char buf[2048];
  struct timeval tv;
  gettimeofday(&tv, NULL);
  double t = (double)(tv.tv_sec - g_t0.tv_sec) + (double)(tv.tv_usec - g_t0.tv_usec) / 1e6;
  int n = snprintf(buf, sizeof(buf), "[%8.3f] %s", t, prefix ? prefix : "");
  if (n < 0) n = 0;
  if ((size_t)n < sizeof(buf)) {
    int m = vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, va);
    if (m > 0) n += m;
  }
  if ((size_t)n >= sizeof(buf) - 1) n = (int)sizeof(buf) - 2;
  if (n == 0 || buf[n - 1] != '\n') buf[n++] = '\n';
  if (g_log_fd >= 0) {
    pthread_mutex_lock(&g_log_lock);
    write_all(g_log_fd, buf, (size_t)n);
    pthread_mutex_unlock(&g_log_lock);
  } else {
    write_all(2, buf, (size_t)n);
  }
}

void log_printf(const char *fmt, ...) {
  va_list va;
  va_start(va, fmt);
  log_vline("", fmt, va);
  va_end(va);
}

void log_step(const char *fmt, ...) {
  char prefix[32];
  va_list va;
  va_start(va, fmt);
  vsnprintf(g_last_step, sizeof(g_last_step), fmt, va);
  va_end(va);
  snprintf(prefix, sizeof(prefix), "[step %d] ", ++g_step_no);
  va_start(va, fmt);
  log_vline(prefix, fmt, va);
  va_end(va);
}

// ---------------------------------------------------------------------------
// module + poison registry (filled before the game runs; read in the handler)
// ---------------------------------------------------------------------------

#define MAX_MODS 8
typedef struct { char name[64]; uintptr_t base; size_t size; } CrashMod;
static CrashMod g_mods[MAX_MODS];
static volatile int g_nmods = 0;

void crash_register_module(const char *name, uintptr_t base, size_t size) {
  if (g_nmods >= MAX_MODS) return;
  CrashMod *m = &g_mods[g_nmods];
  snprintf(m->name, sizeof(m->name), "%s", name);
  m->base = base;
  m->size = size;
  g_nmods++;
}

#define POISON_BASE 0x0000DEAD00000000ull
#define MAX_POISON 4096
typedef struct { char sym[96]; char mod[32]; uint64_t r_offset; } Poison;
static Poison *g_poison = NULL;
static int g_npoison = 0;

uint64_t crash_register_poison(const char *module, const char *symbol, uint64_t r_offset) {
  if (!g_poison) g_poison = calloc(MAX_POISON, sizeof(Poison));
  int idx = g_npoison < MAX_POISON ? g_npoison++ : MAX_POISON - 1;
  if (g_poison) {
    snprintf(g_poison[idx].sym, sizeof(g_poison[idx].sym), "%s", symbol ? symbol : "?");
    snprintf(g_poison[idx].mod, sizeof(g_poison[idx].mod), "%s", module ? module : "?");
    g_poison[idx].r_offset = r_offset;
  }
  return POISON_BASE + ((uint64_t)idx << 8);
}

// ---------------------------------------------------------------------------
// async-signal-safe formatting
// ---------------------------------------------------------------------------

typedef struct { char b[4096]; size_t n; } SBuf;

static void sb_str(SBuf *s, const char *t) {
  while (t && *t && s->n < sizeof(s->b) - 1) s->b[s->n++] = *t++;
}
static void sb_hex(SBuf *s, uint64_t v) {
  char tmp[19]; int i = 18; tmp[i] = 0;
  do { tmp[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && i > 2);
  tmp[--i] = 'x'; tmp[--i] = '0';
  sb_str(s, tmp + i);
}
static void sb_dec(SBuf *s, long v) {
  char tmp[24]; int i = 23; tmp[i] = 0; int neg = v < 0; unsigned long u = neg ? -(unsigned long)v : (unsigned long)v;
  do { tmp[--i] = (char)('0' + u % 10); u /= 10; } while (u);
  if (neg) tmp[--i] = '-';
  sb_str(s, tmp + i);
}
static void sb_addr(SBuf *s, uint64_t a) {
  sb_hex(s, a);
  for (int i = 0; i < g_nmods; i++) {
    if (a >= g_mods[i].base && a < g_mods[i].base + g_mods[i].size) {
      sb_str(s, " ("); sb_str(s, g_mods[i].name); sb_str(s, "+"); sb_hex(s, a - g_mods[i].base); sb_str(s, ")");
      return;
    }
  }
  if (g_poison && a >= POISON_BASE && a < POISON_BASE + ((uint64_t)MAX_POISON << 8)) {
    int idx = (int)((a - POISON_BASE) >> 8);
    if (idx < g_npoison) {
      sb_str(s, " (UNRESOLVED IMPORT '"); sb_str(s, g_poison[idx].sym); sb_str(s, "' of ");
      sb_str(s, g_poison[idx].mod); sb_str(s, ", GOT slot "); sb_hex(s, g_poison[idx].r_offset); sb_str(s, ")");
    }
  }
}

static const char *sig_name(int sig) {
  switch (sig) {
    case SIGSEGV: return "SIGSEGV"; case SIGBUS: return "SIGBUS"; case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE"; case SIGABRT: return "SIGABRT"; case SIGTRAP: return "SIGTRAP";
    default: return "signal";
  }
}

// register access, Darwin vs Linux (the Linux path exists for host tests)
#if defined(__APPLE__)
#define UC_PC(uc)  ((uc)->uc_mcontext->__ss.__pc)
#define UC_LR(uc)  ((uc)->uc_mcontext->__ss.__lr)
#define UC_SP(uc)  ((uc)->uc_mcontext->__ss.__sp)
#define UC_FP(uc)  ((uc)->uc_mcontext->__ss.__fp)
#define UC_X(uc,i) ((uc)->uc_mcontext->__ss.__x[i])
#define UC_FAR(uc) ((uc)->uc_mcontext->__es.__far)
#elif defined(__aarch64__)
#define UC_PC(uc)  ((uc)->uc_mcontext.pc)
#define UC_LR(uc)  ((uc)->uc_mcontext.regs[30])
#define UC_SP(uc)  ((uc)->uc_mcontext.sp)
#define UC_FP(uc)  ((uc)->uc_mcontext.regs[29])
#define UC_X(uc,i) ((uc)->uc_mcontext.regs[i])
#define UC_FAR(uc) ((uc)->uc_mcontext.fault_address)
#endif

static volatile sig_atomic_t g_in_crash = 0;

static void crash_handler(int sig, siginfo_t *si, void *ctx) {
#if defined(UC_PC)
  ucontext_t *uc = (ucontext_t *)ctx;
  if (sig == SIGTRAP && g_trap_hook && g_trap_hook((uintptr_t)UC_PC(uc))) {
    UC_PC(uc) += 4; // skip the brk
    UC_X(uc, 0) = 0;
    return;
  }
  if (crash_probe_active && (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL)) {
    crash_probe_active = 0;
    siglongjmp(crash_probe_jmp, 1);
  }
#endif
  if (g_in_crash) _exit(128 + sig);
  g_in_crash = 1;

  SBuf s; s.n = 0;
  sb_str(&s, "\n==================== CRASH ====================\n");
  sb_str(&s, sig_name(sig)); sb_str(&s, " ("); sb_dec(&s, sig); sb_str(&s, ") code="); sb_dec(&s, si ? si->si_code : 0);
  sb_str(&s, " fault addr="); sb_addr(&s, si ? (uint64_t)(uintptr_t)si->si_addr : 0);
  sb_str(&s, "\nlast step: "); sb_str(&s, g_last_step);
#if defined(UC_PC)
  sb_str(&s, "\nPC  = "); sb_addr(&s, UC_PC(uc));
  sb_str(&s, "\nLR  = "); sb_addr(&s, UC_LR(uc));
  sb_str(&s, "\nSP  = "); sb_hex(&s, UC_SP(uc));
  sb_str(&s, "  FP = "); sb_hex(&s, UC_FP(uc));
  sb_str(&s, "\nFAR = "); sb_addr(&s, UC_FAR(uc));
  for (int i = 0; i < 29; i++) {
    sb_str(&s, (i % 4 == 0) ? "\n" : "  ");
    sb_str(&s, "x"); sb_dec(&s, i); sb_str(&s, i < 10 ? " = " : "= ");
    sb_hex(&s, UC_X(uc, i));
  }
  // frame-pointer backtrace (Android code is built with frame pointers on
  // arm64, so this usually works through the engine as well)
  sb_str(&s, "\nbacktrace (frame pointers):");
  uintptr_t fp = (uintptr_t)UC_FP(uc);
  for (int i = 0; i < 24 && fp && (fp & 7) == 0; i++) {
    uintptr_t *frame = (uintptr_t *)fp;
    uintptr_t ret = frame[1];
    if (!ret) break;
    sb_str(&s, "\n  #"); sb_dec(&s, i); sb_str(&s, " "); sb_addr(&s, ret);
    uintptr_t next = frame[0];
    if (next <= fp) break;
    fp = next;
  }
#endif
  sb_str(&s, "\nloaded modules:");
  for (int i = 0; i < g_nmods; i++) {
    sb_str(&s, "\n  "); sb_str(&s, g_mods[i].name); sb_str(&s, " base="); sb_hex(&s, g_mods[i].base);
    sb_str(&s, " size="); sb_hex(&s, g_mods[i].size);
  }
  sb_str(&s, "\n===============================================\n");
  int fd = g_log_fd >= 0 ? g_log_fd : 2;
  write_all(fd, s.b, s.n);
  fsync(fd);

  // re-raise with the default action so iOS also writes its own crash report
  signal(sig, SIG_DFL);
  raise(sig);
}

void crash_thread_init(void) {
  const size_t sz = 64 * 1024;
  void *mem = malloc(sz); // intentionally leaked: lives as long as the thread
  if (!mem) return;
  stack_t ss;
  ss.ss_sp = mem;
  ss.ss_size = sz;
  ss.ss_flags = 0;
  sigaltstack(&ss, NULL);
}

void crash_install_handlers(void) {
  crash_thread_init();

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = crash_handler;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&sa.sa_mask);
  int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP };
  for (unsigned i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
    sigaction(sigs[i], &sa, NULL);
}
