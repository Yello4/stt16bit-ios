/* test_abi.c -- Linux/aarch64 tests for abi_tramp.S + aa_format.c.
 *
 * The Linux aarch64 calling convention IS the Android one (AAPCS64), so a
 * plain variadic call from this file reaches the trampolines exactly the way
 * a call from libyoyo.so would on the phone.
 * Copyright (c) 2026 Yello4. MIT license. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <wchar.h>
#include "../src/aa_format.h"

int tramp_snprintf(char *buf, size_t n, const char *fmt, ...);
int tramp_sprintf(char *buf, const char *fmt, ...);
int tramp_asprintf(char **out, const char *fmt, ...);
int tramp_sscanf(const char *s, const char *fmt, ...);
int tramp_snprintf_chk(char *s, size_t maxlen, int flag, size_t slen, const char *fmt, ...);
int tramp_sprintf_chk(char *s, int flag, size_t slen, const char *fmt, ...);
int tramp_swprintf(wchar_t *buf, size_t n, const wchar_t *fmt, ...);

static int fails = 0, checks = 0;
#define CHECK_STR(got, want) do { checks++; if (strcmp((got), (want)) != 0) { \
  fails++; printf("FAIL %s:%d\n  got  '%s'\n  want '%s'\n", __FILE__, __LINE__, (got), (want)); } } while (0)
#define CHECK(cond) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

// "v" path: Android code handing its own va_list to vsnprintf. On aarch64
// Linux, va_list is the same AAPCS64 struct, so we can pass its address.
static int call_v(char *buf, size_t n, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = aa_vsnprintf(buf, n, fmt, (aa_va_list *)&ap);
  va_end(ap);
  return r;
}

// host reference via the host's own vsnprintf
static void ref(char *buf, size_t n, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); vsnprintf(buf, n, fmt, ap); va_end(ap);
}

int main(void) {
  char got[512], want[512];

  // ints, strings, chars, mixed with doubles (FP regs) and many args (stack)
  tramp_snprintf(got, sizeof(got), "%d %s %c %u %x", -42, "hi", 'Z', 7u, 0xbeefu);
  CHECK_STR(got, "-42 hi Z 7 beef");

  tramp_snprintf(got, sizeof(got), "%.3f|%e|%g|%d", 3.14159, 1e10, 0.5, 9);
  ref(want, sizeof(want), "%.3f|%e|%g|%d", 3.14159, 1e10, 0.5, 9);
  CHECK_STR(got, want);

  // 12 int args + 10 doubles: exhausts x and q registers -> stack spill
  tramp_snprintf(got, sizeof(got), "%d %d %d %d %d %d %d %d %d %d %d %d | %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f",
                 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, 8.5, 9.5, 10.5);
  CHECK_STR(got, "1 2 3 4 5 6 7 8 9 10 11 12 | 1.5 2.5 3.5 4.5 5.5 6.5 7.5 8.5 9.5 10.5");

  // interleaved int/double order must not matter
  tramp_snprintf(got, sizeof(got), "%f %d %f %s %f %lld", 1.0, 2, 3.0, "four", 5.0, 6LL);
  ref(want, sizeof(want), "%f %d %f %s %f %lld", 1.0, 2, 3.0, "four", 5.0, 6LL);
  CHECK_STR(got, want);

  // width/precision from arguments, flags, length modifiers
  tramp_snprintf(got, sizeof(got), "[%*d] [%-*s] [%.*f] [%05d] [%+d] [%hhd] [%hd] [%zu] [%ld] [%#x] [%p]",
                 6, 42, 5, "ab", 2, 2.71828, 42, 5, 300, 70000, (size_t)123, -5L, 255, (void *)0x1234);
  ref(want, sizeof(want), "[%*d] [%-*s] [%.*f] [%05d] [%+d] [%hhd] [%hd] [%zu] [%ld] [%#x] [%p]",
      6, 42, 5, "ab", 2, 2.71828, 42, 5, (signed char)300, (short)70000, (size_t)123, -5L, 255, (void *)0x1234);
  CHECK_STR(got, want);

  // long double (binary128 on aarch64 Linux == Android)
  tramp_snprintf(got, sizeof(got), "%Lf %.2Lf %d", (long double)1.25, (long double)-1234.5678, 7);
  CHECK_STR(got, "1.250000 -1234.57 7");

  // %n, %%, NULL string
  int nn = -1;
  tramp_snprintf(got, sizeof(got), "abc%n%%%s", &nn, (char *)NULL);
  CHECK_STR(got, "abc%(null)");
  CHECK(nn == 3);

  // truncation semantics + return value
  int r = tramp_snprintf(got, 6, "%s", "hello world");
  CHECK_STR(got, "hello");
  CHECK(r == 11);

  // sprintf / asprintf / _chk variants
  tramp_sprintf(got, "%s-%d", "x", 1);
  CHECK_STR(got, "x-1");
  char *as = NULL;
  r = tramp_asprintf(&as, "%s=%.1f", "pi", 3.14);
  CHECK(as && r == 6); if (as) { CHECK_STR(as, "pi=3.1"); free(as); }
  tramp_snprintf_chk(got, sizeof(got), 0, sizeof(got), "%d/%d", 3, 4);
  CHECK_STR(got, "3/4");
  tramp_sprintf_chk(got, 0, sizeof(got), "%c%c", 'o', 'k');
  CHECK_STR(got, "ok");

  // va_list path (vsnprintf called by Android code with its own va_list)
  call_v(got, sizeof(got), "%d %.2f %s %Lf", 5, 0.25, "v", (long double)2.5);
  CHECK_STR(got, "5 0.25 v 2.500000");

  // wide
  wchar_t w[64];
  tramp_swprintf(w, 64, L"%d-%s", 12, "ab");
  CHECK(wcscmp(w, L"12-ab") == 0);

  // scanf through the trampoline
  int a = 0; float f = 0; double dd = 0; char s[32] = {0}; long double ld = 0; long long ll = 0;
  r = tramp_sscanf("17 2.5 9.75 word 3.125 123456789012", "%d %f %lf %31s %Lf %lld", &a, &f, &dd, s, &ld, &ll);
  CHECK(r == 6); CHECK(a == 17); CHECK(f == 2.5f); CHECK(dd == 9.75); CHECK_STR(s, "word");
  CHECK(ld == 3.125L); CHECK(ll == 123456789012LL);
  int hx = 0; char set[16] = {0};
  r = tramp_sscanf("ff:abc;", "%x:%[a-z];", &hx, set);
  CHECK(r == 2); CHECK(hx == 255); CHECK_STR(set, "abc");
  int skipped = 0;
  r = tramp_sscanf("1 2", "%*d %d", &skipped);
  CHECK(r == 1); CHECK(skipped == 2);

  // binary128 conversions vs the host's real long double
  double samples[] = { 0.0, -0.0, 1.0, -2.5, 3.141592653589793, 1e-300, 4.9e-324, 1.7976931348623157e308,
                       INFINITY, -INFINITY, 1e300, 123456.789 };
  for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
    long double L = samples[i];
    aa_f128 q; memcpy(&q, &L, 16);
    aa_f128 mine = aa_double_to_f128(samples[i]);
    CHECK(mine.lo == q.lo && mine.hi == q.hi);
    double back = aa_f128_to_double(q);
    CHECK(memcmp(&back, &samples[i], 8) == 0);
  }
  { long double L = 1.0L / 3.0L; aa_f128 q; memcpy(&q, &L, 16);
    CHECK(aa_f128_to_double(q) == (double)L); } // rounding matches host
  { long double L = NAN; aa_f128 q; memcpy(&q, &L, 16); CHECK(isnan(aa_f128_to_double(q))); }

  printf("test_abi: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
