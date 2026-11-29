/* jit.c -- getting executable memory on iOS
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 *
 * The iOS 26 TXM flow follows StikDebug's documented "universal" protocol
 * (StikJIT INTEGRATION.md). It is our own implementation; no code was taken
 * from RetroArch's GPL JITSupport.m.
 */
#include <errno.h>
#include <glob.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/types.h>

#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <libkern/OSCacheControl.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

#include "jit.h"
#include "log.h"

#ifndef P_TRACED
#define P_TRACED 0x00000800
#endif
#define CS_OPS_STATUS 0
#define CS_DEBUGGED 0x10000000

#ifdef __APPLE__
int csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize);
// Security.framework SPI (not App Store safe; fine for a sideloaded app)
typedef struct __SecTask *SecTaskRef;
SecTaskRef SecTaskCreateFromSelf(CFAllocatorRef allocator);
CFTypeRef SecTaskCopyValueForEntitlement(SecTaskRef task, CFStringRef entitlement, CFErrorRef *error);
#endif

extern void *jit26_prepare_region(void *addr, size_t len); // abi_tramp.S
extern void jit26_detach(void);

static jit_mode g_mode = JIT_NONE;
static volatile int g_brk_unanswered = 0;

const char *jit_mode_name(jit_mode m) {
  switch (m) { case JIT_CLASSIC: return "classic (mprotect)"; case JIT_TXM: return "iOS 26 TXM (StikDebug script)"; default: return "none"; }
}

size_t jit_page_size(void) { return (size_t)getpagesize(); }

static int query_cs_debugged(void) {
#ifdef __APPLE__
  uint32_t flags = 0;
  if (csops(getpid(), CS_OPS_STATUS, &flags, sizeof(flags)) != 0) return 0;
  return (flags & CS_DEBUGGED) != 0;
#else
  return 1;
#endif
}

static int query_traced(void) {
  struct kinfo_proc info;
  size_t size = sizeof(info);
  int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
  memset(&info, 0, sizeof(info));
  if (sysctl(mib, 4, &info, &size, NULL, 0) != 0) return 0;
#ifdef __APPLE__
  return (info.kp_proc.p_flag & P_TRACED) != 0;
#else
  return 0;
#endif
}

static int query_get_task_allow(void) {
#ifdef __APPLE__
  SecTaskRef task = SecTaskCreateFromSelf(NULL);
  if (!task) return -1;
  CFTypeRef v = SecTaskCopyValueForEntitlement(task, CFSTR("get-task-allow"), NULL);
  int r = (v == kCFBooleanTrue) ? 1 : 0;
  if (v) CFRelease(v);
  CFRelease(task);
  return r;
#else
  return -1;
#endif
}

// The TXM firmware image sits in the Preboot volume on devices that have it.
static int query_txm(int ios_major) {
  if (ios_major && ios_major < 26) return 0; // only matters on iOS 26+
  static const char *patterns[] = {
    "/System/Volumes/Preboot/*/boot/*/usr/standalone/firmware/FUD/Ap,TrustedExecutionMonitor.img4",
    "/private/preboot/*/boot/*/usr/standalone/firmware/FUD/Ap,TrustedExecutionMonitor.img4",
  };
  int readable_any = 0;
  for (unsigned i = 0; i < sizeof(patterns) / sizeof(patterns[0]); i++) {
    glob_t g;
    memset(&g, 0, sizeof(g));
    int rc = glob(patterns[i], 0, NULL, &g);
    if (rc == 0 && g.gl_pathc > 0) { globfree(&g); return 1; }
    if (rc == GLOB_NOMATCH) readable_any = 1;
    globfree(&g);
  }
  (void)readable_any;
  return -1; // could not tell (sandbox may hide Preboot)
}

void jit_query(jit_status *st) {
  memset(st, 0, sizeof(*st));
  size_t n = sizeof(st->os_version);
  if (sysctlbyname("kern.osproductversion", st->os_version, &n, NULL, 0) != 0)
    snprintf(st->os_version, sizeof(st->os_version), "unknown");
  sscanf(st->os_version, "%d.%d", &st->ios_major, &st->ios_minor);
  n = sizeof(st->machine);
  if (sysctlbyname("hw.machine", st->machine, &n, NULL, 0) != 0)
    snprintf(st->machine, sizeof(st->machine), "unknown");
  st->cs_debugged = query_cs_debugged();
  st->traced = query_traced();
  st->get_task_allow = query_get_task_allow();
  st->txm = query_txm(st->ios_major);
  log_printf("jit: iOS %s on %s, CS_DEBUGGED=%d, P_TRACED=%d, TXM=%d, get-task-allow=%d, page=%zu",
             st->os_version, st->machine, st->cs_debugged, st->traced, st->txm, st->get_task_allow,
             jit_page_size());
}

jit_mode jit_choose(const jit_status *st, const char *ov, char *why, size_t n) {
  if (why && n) why[0] = 0;
  if (!st->cs_debugged) {
    snprintf(why, n, "JIT is not enabled (no debugger has attached).");
    return JIT_NONE;
  }
  int want_txm;
  if (ov && !strcmp(ov, "txm")) want_txm = 1;
  else if (ov && !strcmp(ov, "classic")) want_txm = 0;
  else if (st->txm == 1) want_txm = 1;
  else if (st->txm == 0) want_txm = 0;
  else want_txm = (st->ios_major >= 26 && st->traced); // unknown: script still attached => TXM flow
  if (want_txm && !st->traced) {
    snprintf(why, n, "This iPhone needs StikDebug's universal.js script for JIT (iOS 26), but the "
                     "debugger already left. In StikDebug, pick this app and choose the script "
                     "universal.js, then try again.");
    return JIT_NONE;
  }
  return want_txm ? JIT_TXM : JIT_CLASSIC;
}

static int trap_hook(uintptr_t pc) {
  if (pc && *(const uint32_t *)pc == 0xd43e01a0u) { // brk #0xf00d
    g_brk_unanswered = 1;
    return 1;
  }
  return 0;
}

int jit_begin(jit_mode mode) {
  g_mode = mode;
  if (mode == JIT_TXM) crash_set_trap_hook(trap_hook);
  log_printf("jit: begin, mode %s", jit_mode_name(mode));
  return mode == JIT_NONE ? -1 : 0;
}

#ifdef __APPLE__
static int make_exec_classic(void *addr, size_t len) {
  if (mprotect(addr, len, PROT_READ | PROT_EXEC) == 0) return 0;
  int e = errno;
  // fallback: alias a writable scratch copy onto the same address, then RX
  void *scratch = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (scratch == MAP_FAILED) return -1;
  memcpy(scratch, addr, len);
  vm_address_t target = (vm_address_t)addr;
  vm_prot_t cur = 0, max = 0;
  kern_return_t kr = vm_remap(mach_task_self(), &target, len, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                              mach_task_self(), (vm_address_t)scratch, FALSE, &cur, &max, VM_INHERIT_NONE);
  if (kr != KERN_SUCCESS || target != (vm_address_t)addr) {
    log_printf("jit: mprotect RX failed (errno %d) and vm_remap fallback failed (kr %d)", e, kr);
    return -1;
  }
  if (mprotect(addr, len, PROT_READ | PROT_EXEC) != 0) {
    log_printf("jit: mprotect RX failed twice (errno %d then %d)", e, errno);
    return -1;
  }
  log_printf("jit: used vm_remap fallback for %p (+0x%zx)", addr, len);
  return 0;
}

static int make_exec_txm(void *addr, size_t len) {
  void *saved = malloc(len);
  if (!saved) return -1;
  memcpy(saved, addr, len);
  void *p = mmap(addr, len, PROT_READ | PROT_EXEC, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
  if (p != addr) {
    log_printf("jit/txm: could not map %p RX (errno %d)", addr, errno);
    free(saved);
    return -1;
  }
  g_brk_unanswered = 0;
  void *rx = jit26_prepare_region(addr, len);
  if (g_brk_unanswered || rx == NULL) {
    log_printf("jit/txm: nobody answered the JIT request (is StikDebug running universal.js?)");
    free(saved);
    return -1;
  }
  if (rx != addr) {
    log_printf("jit/txm: script prepared %p instead of %p; cannot continue", rx, addr);
    free(saved);
    return -1;
  }
  vm_address_t rw = 0;
  vm_prot_t cur = 0, max = 0;
  kern_return_t kr = vm_remap(mach_task_self(), &rw, len, 0, VM_FLAGS_ANYWHERE, mach_task_self(),
                              (vm_address_t)addr, FALSE, &cur, &max, VM_INHERIT_NONE);
  if (kr != KERN_SUCCESS) { log_printf("jit/txm: vm_remap failed (kr %d)", kr); free(saved); return -1; }
  if (mprotect((void *)rw, len, PROT_READ | PROT_WRITE) != 0) {
    log_printf("jit/txm: RW alias mprotect failed (errno %d, max prot %d)", errno, max);
    free(saved);
    return -1;
  }
  memcpy((void *)rw, saved, len);
  free(saved);
  munmap((void *)rw, len);
  return 0;
}
#endif

int jit_make_exec(void *addr, size_t len, void *ctx) {
  (void)ctx;
  int rc = -1;
#ifdef __APPLE__
  if (g_mode == JIT_CLASSIC) rc = make_exec_classic(addr, len);
  else if (g_mode == JIT_TXM) rc = make_exec_txm(addr, len);
  if (rc == 0) sys_icache_invalidate(addr, len);
#else
  rc = mprotect(addr, len, PROT_READ | PROT_EXEC);
  if (rc == 0) __builtin___clear_cache((char *)addr, (char *)addr + len);
#endif
  return rc;
}

int jit_selftest(void) {
  const size_t ps = jit_page_size();
  uint32_t *code = mmap(NULL, ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (code == MAP_FAILED) return 0;
  code[0] = 0x52800540u; // mov w0, #42
  code[1] = 0xd65f03c0u; // ret
  if (jit_make_exec(code, ps, NULL) != 0) { log_printf("jit: self-test could not make a page executable"); return 0; }
  int result = -1;
  crash_probe_active = 1;
  if (sigsetjmp(crash_probe_jmp, 1) == 0) {
    result = ((int (*)(void))code)();
    crash_probe_active = 0;
  } else {
    log_printf("jit: self-test CRASHED when running generated code");
  }
  log_printf("jit: self-test %s (got %d)", result == 42 ? "passed" : "FAILED", result);
  return result == 42;
}

int jit_end(void) {
  if (g_mode == JIT_TXM) {
    g_brk_unanswered = 0;
    jit26_detach();
    log_printf("jit/txm: detach request %s", g_brk_unanswered ? "was not answered" : "sent");
    crash_set_trap_hook(NULL);
  }
  return 0;
}

void jit_stikdebug_url(char *out, size_t n, const char *bundle_id, int with_script) {
  snprintf(out, n, "stikdebug://enable-jit?bundle-id=%s&pid=%d%s", bundle_id ? bundle_id : "",
           (int)getpid(), with_script ? "&script-name=universal.js" : "");
}
