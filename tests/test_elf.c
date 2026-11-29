/* test_elf.c -- loads testlib*.so with src/so_util.c on Linux/aarch64 and
 * checks relocation, import resolution, weak/poisoned imports, TPIDR_EL0
 * patching, 16 KB page planning and init_array.
 * Copyright (c) 2026 Yello4. MIT license. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include <sys/wait.h>
#include "../src/so_util.h"
#include "../src/log.h"

static int fails = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static int fake_mul(int a, int b) { return a * b; }
static int fake_value = 1000;

static const DynLibFunction table[] = {
  { "ext_mul", (uintptr_t)&fake_mul },
  { "ext_value", (uintptr_t)&fake_value },
  { "__stack_chk_fail", (uintptr_t)&abort },
};

#define IOS_PAGE 16384
static void *alloc16k(size_t size) { // 16 KB aligned like iOS pages
  uint8_t *p = mmap(NULL, size + IOS_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return NULL;
  return (void *)(((uintptr_t)p + IOS_PAGE - 1) & ~(uintptr_t)(IOS_PAGE - 1));
}
static int exec_runs = 0;
static int make_rx(void *addr, size_t len, void *ctx) {
  (void)ctx;
  exec_runs++;
  return mprotect(addr, len, PROT_READ | PROT_EXEC);
}

static void test_one(const char *path) {
  printf("-- %s\n", path);
  so_module *mod = calloc(1, sizeof(*mod));
  so_set_allocator(alloc16k);
  CHECK(so_load(mod, path, IOS_PAGE) == 0);
  if (!mod->base) return;
  CHECK(((uintptr_t)mod->base & (IOS_PAGE - 1)) == 0);
  CHECK(so_relocate(mod) == 0);
  CHECK(so_resolve(mod, table, 3, NULL) == 0);
  CHECK(mod->stat_unresolved == 1);   // missing_func
  CHECK(mod->stat_weak_null == 1);    // maybe_missing
  CHECK(so_patch_tpidr(mod) >= 1);
  exec_runs = 0;
  CHECK(so_finalize(mod, make_rx, NULL) == 0);
  CHECK(exec_runs >= 1);
  so_flush_icache(mod);
  so_run_init(mod);

  int (*lib_add)(int, int) = (void *)so_symbol(mod, "lib_add");
  int (*lib_call_ext)(int, int) = (void *)so_symbol(mod, "lib_call_ext");
  const char *(*lib_name)(int) = (void *)so_symbol(mod, "lib_name");
  int (*lib_counter_via_ptr)(void) = (void *)so_symbol(mod, "lib_counter_via_ptr");
  int (*lib_ctor)(void) = (void *)so_symbol(mod, "lib_ctor");
  int (*lib_weak_is_null)(void) = (void *)so_symbol(mod, "lib_weak_is_null");
  unsigned long (*lib_read_guard)(void) = (void *)so_symbol(mod, "lib_read_guard");
  int (*lib_protected)(int) = (void *)so_symbol(mod, "lib_protected");
  int (*lib_tls_get)(void) = (void *)so_symbol(mod, "lib_tls_get");
  void (*lib_tls_set)(int) = (void *)so_symbol(mod, "lib_tls_set");
  CHECK(lib_add && lib_call_ext && lib_name && lib_counter_via_ptr && lib_ctor && lib_weak_is_null &&
        lib_read_guard && lib_protected);
  CHECK(so_symbol(mod, "does_not_exist") == 0);
  if (!lib_add) return;

  CHECK(lib_add(2, 3) == 10);                 // 2+3+counter(5)
  CHECK(lib_call_ext(6, 7) == 42 + 1000 + 1); // import, data import, ABS64 import
  CHECK(strcmp(lib_name(2), "two") == 0);     // RELATIVE
  CHECK(lib_counter_via_ptr() == 5);
  CHECK(lib_ctor() == 1234);                  // init_array ran
  CHECK(lib_weak_is_null() == 1);
  CHECK(lib_read_guard() == SO_TLS_GUARD_VALUE); // TPIDR_EL0 patch works
  CHECK(lib_protected(3) == 6);               // canary check passes
  if (lib_tls_get && lib_tls_set) {
    CHECK(lib_tls_get() == 77);
    lib_tls_set(5);
    CHECK(lib_tls_get() == 5);
  }

  // calling a poisoned import crashes at a recognisable PC, and the crash
  // handler names the import in log.txt (checked in a child process)
  static int crash_tested = 0;
  int (*lib_call_missing)(void) = (void *)so_symbol(mod, "lib_call_missing");
  if (!crash_tested && lib_call_missing) {
    crash_tested = 1;
    pid_t pid = fork();
    if (pid == 0) {
      crash_install_handlers();
      log_step("calling a poisoned import on purpose");
      lib_call_missing();
      _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status));
    FILE *lf = fopen("log.txt", "r");
    char line[512]; int found = 0, pcmod = 0;
    while (lf && fgets(line, sizeof(line), lf)) {
      if (strstr(line, "UNRESOLVED IMPORT 'missing_func'")) found = 1;
      if (strstr(line, "PC  = ") && strstr(line, "UNRESOLVED IMPORT")) pcmod = 1;
    }
    if (lf) fclose(lf);
    CHECK(found);
    CHECK(pcmod);
  }

  // poisoned import: the GOT slot holds a recognisable value
  uint64_t poison = crash_register_poison("x", "y", 0); // next index
  CHECK((poison >> 32) == 0xDEADull);

  // dl_iterate_phdr / dladdr
  struct { const char *fname; void *fbase; const char *sname; void *saddr; } info;
  CHECK(so_dladdr((void *)lib_add, &info) == 1);
  CHECK(info.fbase == mod->base && info.sname && strcmp(info.sname, "lib_add") == 0);
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  log_init(".");
  for (int i = 1; i < argc; i++) {
    if (strstr(argv[i], "mixed")) { // expected: code and data share a 16 KB page
      so_module *m = calloc(1, sizeof(*m));
      so_set_allocator(alloc16k);
      CHECK(so_load(m, argv[i], IOS_PAGE) == 0);
      so_relocate(m);
      so_finalize(m, make_rx, NULL);
      CHECK(m->stat_mixed_pages >= 1);
      continue;
    }
    test_one(argv[i]);
  }

  // adrp encoder sanity: page delta 0 and +1, and negative
  CHECK(so_encode_adrp(8, 0x1000, 0x1000) == 0x90000008u);
  CHECK(so_encode_adrp(0, 0x1000, 0x2000) == 0xb0000000u);
  CHECK(so_encode_adrp(1, 0x2000, 0x1000) == 0xf0ffffe1u);

  printf("test_elf: %d checks, %d failures (log in tests/build/log.txt)\n", checks, fails);
  return fails ? 1 : 0;
}
