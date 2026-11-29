/* aa_format.h -- reading Android (AAPCS64) variadic arguments, and the
 * printf/scanf converters built on top of that.
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 */
#ifndef STT_AA_FORMAT_H
#define STT_AA_FORMAT_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <wchar.h>

// The AAPCS64 va_list. On Android, `va_list` is this struct; a function that
// takes a va_list parameter receives a pointer to (a copy of) it in a
// register, because the struct is bigger than 16 bytes.
typedef struct aa_va_list {
  void *stack;
  void *gr_top;
  void *vr_top;
  int32_t gr_offs;
  int32_t vr_offs;
} aa_va_list;

// IEEE binary128 (Android's `long double` on arm64). Apple's is a double.
typedef struct { uint64_t lo, hi; } aa_f128;
// A 16-byte vector, so a C function returns it in q0 like Android code expects.
typedef uint64_t aa_f128v __attribute__((vector_size(16)));

uint64_t aa_va_gp(aa_va_list *va);      // next int/pointer argument
double   aa_va_double(aa_va_list *va);  // next double (float is promoted)
aa_f128  aa_va_f128(aa_va_list *va);    // next long double

double  aa_f128_to_double(aa_f128 v);
aa_f128 aa_double_to_f128(double d);
aa_f128v aa_f128_to_vec(aa_f128 v);

// Format into buf (always NUL-terminated if size > 0). Returns the length the
// full output would have, like vsnprintf.
int aa_vsnprintf(char *buf, size_t size, const char *fmt, aa_va_list *va);
// Format into a fresh malloc'd string (*out), returns length or -1.
int aa_vasprintf(char **out, const char *fmt, aa_va_list *va);

// scanf: converts the format for the host and reads the pointer arguments.
#define AA_SCAN_MAX_ARGS 32
typedef struct {
  char fmt[1024];
  void *ptrs[AA_SCAN_MAX_ARGS];
  int nptrs;
  // long double results scanned into temporaries, converted afterwards
  int nfix;
  struct { double tmp; aa_f128 *dst; } fix[AA_SCAN_MAX_ARGS];
} aa_scan;
int  aa_scan_prepare(aa_scan *s, const char *fmt, aa_va_list *va);
void aa_scan_finish(aa_scan *s, int nassigned);
int  aa_vsscanf(const char *str, const char *fmt, aa_va_list *va);
int  aa_vfscanf(FILE *f, const char *fmt, aa_va_list *va);

// Entry points reached from abi_tramp.S (Android variadic) or directly from
// Android code passing a va_list (the "v" versions get aa_va_list *).
int aa_sprintf(char *buf, const char *fmt, aa_va_list *va);
int aa_snprintf(char *buf, size_t n, const char *fmt, aa_va_list *va);
int aa_asprintf(char **out, const char *fmt, aa_va_list *va);
int aa_swprintf(wchar_t *buf, size_t n, const wchar_t *fmt, aa_va_list *va);
int aa_sscanf(const char *str, const char *fmt, aa_va_list *va);
int aa_snprintf_chk(char *s, size_t maxlen, int flag, size_t slen, const char *fmt, aa_va_list *va);
int aa_sprintf_chk(char *s, int flag, size_t slen, const char *fmt, aa_va_list *va);

// set by aa_vsnprintf when it meets a positional (%1$d) argument
extern int aa_warned_positional;

#endif
