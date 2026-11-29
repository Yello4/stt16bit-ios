/* testlib.c -- a tiny Android-style shared library used ONLY to test the ELF
 * loader on the Linux host. Built with --target=aarch64-linux-android; it has
 * nothing to do with the game. Copyright (c) 2026 Yello4. MIT license. */

extern int ext_mul(int a, int b);          // JUMP_SLOT import (from our table)
extern int ext_value;                      // GLOB_DAT import (data)
extern int maybe_missing(void) __attribute__((weak)); // weak, never provided
extern int missing_func(void);             // strong, never provided -> poisoned

int counter = 5;
static const char *names[] = { "zero", "one", "two" }; // RELATIVE relocs
int *counter_ptr = &counter;                           // RELATIVE reloc
int (*mul_ptr)(int, int) = ext_mul;                    // ABS64 import
int ctor_ran = 0;
__thread int tls_var = 77;                             // ELF TLS

__attribute__((constructor)) static void init_me(void) { ctor_ran = ext_value + 234; }

int lib_add(int a, int b) { return a + b + counter; }
int lib_call_ext(int a, int b) { return ext_mul(a, b) + ext_value + mul_ptr(1, 1); }
const char *lib_name(int i) { return names[i]; }
int lib_counter_via_ptr(void) { return *counter_ptr; }
int lib_ctor(void) { return ctor_ran; }
int lib_weak_is_null(void) { return maybe_missing == 0; }
int lib_call_missing(void) { return missing_func(); }
int lib_tls_get(void) { return tls_var; }
void lib_tls_set(int v) { tls_var = v; }

// what -fstack-protector emits on Android: read the canary at TPIDR_EL0+0x28
unsigned long lib_read_guard(void) {
  unsigned long tp;
  __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
  return *(unsigned long *)(tp + 0x28);
}

// a function that the compiler protects with a canary
int lib_protected(int n) {
  volatile char buf[64];
  for (int i = 0; i < 64; i++) buf[i] = (char)(n + i);
  return buf[n & 63];
}
