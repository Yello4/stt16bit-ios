/* aa_format.c -- reading Android (AAPCS64) variadic arguments, and the
 * printf/scanf converters built on top of that.
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 *
 * printf: we walk the format ourselves, pull each argument out of the
 * AAPCS64 va_list with the right rule (integer registers, FP registers or the
 * stack), then let the host snprintf format that single conversion. This
 * never needs to build an Apple va_list, so it behaves the same on iOS and on
 * the Linux test host. `long double` (128-bit on Android, 64-bit on Apple) is
 * converted to double first.
 *
 * scanf: every conversion takes a pointer, so we collect the pointers and call
 * the host sscanf with a fixed list of 32 pointer arguments (passing extra
 * arguments to a variadic function is fine). %Lf etc. scan into a temporary
 * double that is widened to binary128 afterwards.
 */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "aa_format.h"

int aa_warned_positional = 0;

// ---------------------------------------------------------------------------
// AAPCS64 va_arg
// ---------------------------------------------------------------------------

uint64_t aa_va_gp(aa_va_list *va) {
  uint64_t v;
  if (va->gr_offs < 0) {
    memcpy(&v, (char *)va->gr_top + va->gr_offs, 8);
    va->gr_offs += 8;
    return v;
  }
  memcpy(&v, va->stack, 8);
  va->stack = (char *)va->stack + 8;
  return v;
}

double aa_va_double(aa_va_list *va) {
  double d;
  if (va->vr_offs < 0) {
    memcpy(&d, (char *)va->vr_top + va->vr_offs, 8); // low 8 bytes of qN
    va->vr_offs += 16;
    return d;
  }
  memcpy(&d, va->stack, 8);
  va->stack = (char *)va->stack + 8;
  return d;
}

aa_f128 aa_va_f128(aa_va_list *va) {
  aa_f128 v;
  if (va->vr_offs < 0) {
    memcpy(&v, (char *)va->vr_top + va->vr_offs, 16);
    va->vr_offs += 16;
    return v;
  }
  uintptr_t s = ((uintptr_t)va->stack + 15) & ~(uintptr_t)15;
  memcpy(&v, (void *)s, 16);
  va->stack = (void *)(s + 16);
  return v;
}

// ---------------------------------------------------------------------------
// binary128 <-> double
// ---------------------------------------------------------------------------

double aa_f128_to_double(aa_f128 v) {
  const uint64_t sign = v.hi >> 63;
  const int64_t e = (int64_t)((v.hi >> 48) & 0x7fff);
  const uint64_t mhi = v.hi & 0xffffffffffffull; // top 48 fraction bits
  uint64_t out;
  if (e == 0x7fff) {
    uint64_t frac = (mhi << 4) | (v.lo >> 60);
    if ((mhi | v.lo) && !frac) frac = 1ull << 51; // keep NaN a NaN
    out = (sign << 63) | (0x7ffull << 52) | frac;
  } else if (e == 0) {
    out = sign << 63; // zero or binary128 subnormal: far below double range
  } else {
    int64_t ue = e - 16383;
    uint64_t frac = (mhi << 4) | (v.lo >> 60);
    uint64_t rest = v.lo & ((1ull << 60) - 1);
    if (ue > 1023) {
      out = (sign << 63) | (0x7ffull << 52);
    } else if (ue >= -1022) {
      // round to nearest, ties to even
      if (rest > (1ull << 59) || (rest == (1ull << 59) && (frac & 1))) frac++;
      uint64_t de = (uint64_t)(ue + 1023);
      if (frac >> 52) { frac = 0; de++; }
      out = de >= 0x7ff ? (sign << 63) | (0x7ffull << 52) : (sign << 63) | (de << 52) | frac;
    } else {
      int shift = (int)(-1022 - ue);
      uint64_t m = (1ull << 52) | frac;
      out = (sign << 63) | (shift > 53 ? 0 : (m >> shift));
    }
  }
  double d;
  memcpy(&d, &out, 8);
  return d;
}

aa_f128 aa_double_to_f128(double d) {
  uint64_t b;
  memcpy(&b, &d, 8);
  const uint64_t sign = b >> 63;
  int64_t e = (int64_t)((b >> 52) & 0x7ff);
  uint64_t frac = b & ((1ull << 52) - 1);
  aa_f128 r;
  uint64_t e15;
  if (e == 0x7ff) {
    e15 = 0x7fff;
  } else if (e == 0) {
    if (!frac) { r.hi = sign << 63; r.lo = 0; return r; }
    int lz = __builtin_clzll(frac) - 11; // shift so bit 52 becomes set
    frac = (frac << lz) & ((1ull << 52) - 1);
    e15 = (uint64_t)(-1022 - lz + 16383);
  } else {
    e15 = (uint64_t)(e - 1023 + 16383);
  }
  r.hi = (sign << 63) | (e15 << 48) | (frac >> 4);
  r.lo = frac << 60;
  return r;
}

aa_f128v aa_f128_to_vec(aa_f128 v) {
  aa_f128v r;
  r[0] = v.lo;
  r[1] = v.hi;
  return r;
}

// ---------------------------------------------------------------------------
// printf
// ---------------------------------------------------------------------------

typedef struct { char *buf; size_t cap; size_t len; } Out;

static void out_put(Out *o, const char *s, size_t n) {
  if (o->buf && o->cap && o->len < o->cap - 1) {
    size_t room = o->cap - 1 - o->len;
    memcpy(o->buf + o->len, s, n < room ? n : room);
  }
  o->len += n;
}

// format one conversion with the host snprintf and append it
#define EMIT(spec, arg) do { \
    char tmp_[256]; \
    int n_ = snprintf(tmp_, sizeof(tmp_), spec, arg); \
    if (n_ < 0) break; \
    if ((size_t)n_ < sizeof(tmp_)) { out_put(o, tmp_, (size_t)n_); break; } \
    char *big_ = malloc((size_t)n_ + 1); \
    if (!big_) break; \
    snprintf(big_, (size_t)n_ + 1, spec, arg); \
    out_put(o, big_, (size_t)n_); \
    free(big_); \
  } while (0)

static int vformat(Out *o, const char *fmt, aa_va_list *va) {
  const char *p = fmt;
  while (*p) {
    if (*p != '%') {
      const char *q = strchr(p, '%');
      size_t n = q ? (size_t)(q - p) : strlen(p);
      out_put(o, p, n);
      p += n;
      continue;
    }
    const char *start = p++;
    if (*p == '%') { out_put(o, "%", 1); p++; continue; }

    char spec[64];
    size_t sl = 0;
    spec[sl++] = '%';

    // positional arguments ("%2$d") are not supported; detect and warn
    const char *d = p;
    while (*d >= '0' && *d <= '9') d++;
    if (d != p && *d == '$') { aa_warned_positional = 1; p = d + 1; }

    while (*p && strchr("-+ #0'", *p)) { if (sl < 40) spec[sl++] = *p; p++; }
    if (*p == '*') {
      int w = (int)aa_va_gp(va);
      sl += (size_t)snprintf(spec + sl, sizeof(spec) - sl, "%d", w);
      p++;
    } else {
      while (*p >= '0' && *p <= '9') { if (sl < 48) spec[sl++] = *p; p++; }
    }
    if (*p == '.') {
      spec[sl++] = '.';
      p++;
      if (*p == '*') {
        int pr = (int)aa_va_gp(va);
        if (pr >= 0) sl += (size_t)snprintf(spec + sl, sizeof(spec) - sl, "%d", pr);
        else sl--; // negative precision = as if omitted
        p++;
      } else {
        while (*p >= '0' && *p <= '9') { if (sl < 56) spec[sl++] = *p; p++; }
      }
    }
    // length modifier: 0 none, 1 hh, 2 h, 3 l, 4 ll/q/j, 5 L, 6 z/t
    int len = 0;
    if (*p == 'h') { len = 2; p++; if (*p == 'h') { len = 1; p++; } }
    else if (*p == 'l') { len = 3; p++; if (*p == 'l') { len = 4; p++; } }
    else if (*p == 'q' || *p == 'j') { len = 4; p++; }
    else if (*p == 'L') { len = 5; p++; }
    else if (*p == 'z' || *p == 't') { len = 6; p++; }

    const char conv = *p;
    if (!conv) { out_put(o, start, strlen(start)); break; }
    p++;

    switch (conv) {
      case 'd': case 'i': case 'o': case 'u': case 'x': case 'X': {
        uint64_t v = aa_va_gp(va);
        const int is_signed = (conv == 'd' || conv == 'i');
        static const char *mods[] = { "", "hh", "h", "l", "ll", "ll", "z" };
        sl += (size_t)snprintf(spec + sl, sizeof(spec) - sl, "%s%c", mods[len], conv);
        switch (len) {
          case 0: if (is_signed) EMIT(spec, (int)v); else EMIT(spec, (unsigned)v); break;
          case 1: if (is_signed) EMIT(spec, (int)(signed char)v); else EMIT(spec, (unsigned)(unsigned char)v); break;
          case 2: if (is_signed) EMIT(spec, (int)(short)v); else EMIT(spec, (unsigned)(unsigned short)v); break;
          case 3: if (is_signed) EMIT(spec, (long)v); else EMIT(spec, (unsigned long)v); break;
          case 6: if (is_signed) EMIT(spec, (long)v); else EMIT(spec, (size_t)v); break;
          default: if (is_signed) EMIT(spec, (long long)v); else EMIT(spec, (unsigned long long)v); break;
        }
        break;
      }
      case 'c': {
        uint64_t v = aa_va_gp(va);
        if (len == 3) { spec[sl++] = 'l'; spec[sl++] = 'c'; spec[sl] = 0; EMIT(spec, (wint_t)v); }
        else { spec[sl++] = 'c'; spec[sl] = 0; EMIT(spec, (int)v); }
        break;
      }
      case 's': {
        const void *s = (const void *)(uintptr_t)aa_va_gp(va);
        if (len == 3) { spec[sl++] = 'l'; spec[sl++] = 's'; spec[sl] = 0; EMIT(spec, s ? (const wchar_t *)s : L"(null)"); }
        else { spec[sl++] = 's'; spec[sl] = 0; EMIT(spec, s ? (const char *)s : "(null)"); }
        break;
      }
      case 'p': {
        void *v = (void *)(uintptr_t)aa_va_gp(va);
        spec[sl++] = 'p'; spec[sl] = 0;
        EMIT(spec, v);
        break;
      }
      case 'n': {
        void *ptr = (void *)(uintptr_t)aa_va_gp(va);
        if (ptr) {
          switch (len) {
            case 1: *(signed char *)ptr = (signed char)o->len; break;
            case 2: *(short *)ptr = (short)o->len; break;
            case 3: case 4: case 6: *(long long *)ptr = (long long)o->len; break;
            default: *(int *)ptr = (int)o->len; break;
          }
        }
        break;
      }
      case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
        double v = (len == 5) ? aa_f128_to_double(aa_va_f128(va)) : aa_va_double(va);
        spec[sl++] = conv; spec[sl] = 0;
        EMIT(spec, v);
        break;
      }
      case 'm': {
        const char *e = strerror(errno);
        out_put(o, e, strlen(e));
        break;
      }
      default:
        out_put(o, start, (size_t)(p - start)); // unknown: copy verbatim
        break;
    }
  }
  return (int)o->len;
}

int aa_vsnprintf(char *buf, size_t size, const char *fmt, aa_va_list *va) {
  Out o = { buf, size, 0 };
  if (!fmt) fmt = "(null fmt)";
  vformat(&o, fmt, va);
  if (buf && size) buf[o.len < size ? o.len : size - 1] = 0;
  return (int)o.len;
}

int aa_vasprintf(char **out, const char *fmt, aa_va_list *va) {
  aa_va_list copy = *va;
  int n = aa_vsnprintf(NULL, 0, fmt, &copy);
  if (n < 0) { *out = NULL; return -1; }
  char *b = malloc((size_t)n + 1);
  if (!b) { *out = NULL; return -1; }
  aa_vsnprintf(b, (size_t)n + 1, fmt, va);
  *out = b;
  return n;
}

int aa_sprintf(char *buf, const char *fmt, aa_va_list *va) { return aa_vsnprintf(buf, (size_t)1 << 30, fmt, va); }
int aa_snprintf(char *buf, size_t n, const char *fmt, aa_va_list *va) { return aa_vsnprintf(buf, n, fmt, va); }
int aa_asprintf(char **out, const char *fmt, aa_va_list *va) { return aa_vasprintf(out, fmt, va); }
int aa_snprintf_chk(char *s, size_t maxlen, int flag, size_t slen, const char *fmt, aa_va_list *va) {
  (void)flag; (void)slen;
  return aa_vsnprintf(s, maxlen, fmt, va);
}
int aa_sprintf_chk(char *s, int flag, size_t slen, const char *fmt, aa_va_list *va) {
  (void)flag;
  return aa_vsnprintf(s, slen ? slen : (size_t)1 << 30, fmt, va);
}

// wide printf: narrow the format (it is ASCII in practice), format, widen.
int aa_swprintf(wchar_t *buf, size_t n, const wchar_t *fmt, aa_va_list *va) {
  char nfmt[512];
  size_t i = 0;
  for (; fmt && fmt[i] && i < sizeof(nfmt) - 1; i++) nfmt[i] = (char)(fmt[i] < 128 ? fmt[i] : '?');
  nfmt[i] = 0;
  char tmp[2048];
  int len = aa_vsnprintf(tmp, sizeof(tmp), nfmt, va);
  if (!buf || !n) return len;
  size_t o = 0;
  const unsigned char *s = (const unsigned char *)tmp;
  while (*s && o < n - 1) { // minimal UTF-8 decode
    uint32_t c = *s++;
    if (c >= 0xf0 && s[0] && s[1] && s[2]) { c = ((c & 7) << 18) | ((s[0] & 63) << 12) | ((s[1] & 63) << 6) | (s[2] & 63); s += 3; }
    else if (c >= 0xe0 && s[0] && s[1]) { c = ((c & 15) << 12) | ((s[0] & 63) << 6) | (s[1] & 63); s += 2; }
    else if (c >= 0xc0 && s[0]) { c = ((c & 31) << 6) | (s[0] & 63); s += 1; }
    buf[o++] = (wchar_t)c;
  }
  buf[o] = 0;
  return (len >= 0 && (size_t)len < n) ? (int)o : -1; // swprintf: -1 when truncated
}

// ---------------------------------------------------------------------------
// scanf
// ---------------------------------------------------------------------------

int aa_scan_prepare(aa_scan *s, const char *fmt, aa_va_list *va) {
  size_t o = 0;
  s->nptrs = 0;
  s->nfix = 0;
  const char *p = fmt;
#define PUT(c) do { if (o < sizeof(s->fmt) - 1) s->fmt[o++] = (c); } while (0)
  while (*p) {
    if (*p != '%') { PUT(*p++); continue; }
    PUT(*p++);
    if (*p == '%') { PUT(*p++); continue; }
    int suppress = 0;
    if (*p == '*') { suppress = 1; PUT(*p++); }
    while (*p >= '0' && *p <= '9') PUT(*p++);
    int is_L = 0;
    if (*p == 'h') { PUT(*p++); if (*p == 'h') PUT(*p++); }
    else if (*p == 'l') { PUT(*p++); if (*p == 'l') PUT(*p++); }
    else if (*p == 'q' || *p == 'j') { PUT('l'); PUT('l'); p++; }
    else if (*p == 'z' || *p == 't') PUT(*p++);
    else if (*p == 'L') { is_L = 1; p++; }
    char conv = *p;
    if (!conv) break;
    if (conv == '[') {
      PUT(*p++);
      if (*p == '^') PUT(*p++);
      if (*p == ']') PUT(*p++);
      while (*p && *p != ']') PUT(*p++);
      if (*p == ']') PUT(*p++);
    } else {
      if (is_L) {
        if (strchr("feEgGaA", conv)) PUT('l');
        else { PUT('l'); PUT('l'); } // %Ld == %lld in glibc/bionic
      }
      PUT(*p++);
    }
    if (suppress) continue;
    if (s->nptrs >= AA_SCAN_MAX_ARGS) { s->fmt[o] = 0; return -1; }
    void *ptr = (void *)(uintptr_t)aa_va_gp(va);
    if (is_L && strchr("feEgGaA", conv)) {
      s->fix[s->nfix].dst = ptr;
      s->fix[s->nfix].tmp = 0;
      ptr = &s->fix[s->nfix].tmp;
      s->nfix++;
    }
    s->ptrs[s->nptrs++] = ptr;
  }
#undef PUT
  s->fmt[o] = 0;
  for (int i = s->nptrs; i < AA_SCAN_MAX_ARGS; i++) s->ptrs[i] = NULL;
  return s->nptrs;
}

void aa_scan_finish(aa_scan *s, int nassigned) {
  (void)nassigned;
  for (int i = 0; i < s->nfix; i++)
    if (s->fix[i].dst) *s->fix[i].dst = aa_double_to_f128(s->fix[i].tmp);
}

#define SCAN_ARGS(s) \
  s.ptrs[0], s.ptrs[1], s.ptrs[2], s.ptrs[3], s.ptrs[4], s.ptrs[5], s.ptrs[6], s.ptrs[7], \
  s.ptrs[8], s.ptrs[9], s.ptrs[10], s.ptrs[11], s.ptrs[12], s.ptrs[13], s.ptrs[14], s.ptrs[15], \
  s.ptrs[16], s.ptrs[17], s.ptrs[18], s.ptrs[19], s.ptrs[20], s.ptrs[21], s.ptrs[22], s.ptrs[23], \
  s.ptrs[24], s.ptrs[25], s.ptrs[26], s.ptrs[27], s.ptrs[28], s.ptrs[29], s.ptrs[30], s.ptrs[31]

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wformat-nonliteral"
#pragma clang diagnostic ignored "-Wformat-extra-args"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#pragma GCC diagnostic ignored "-Wformat-extra-args"
#endif

int aa_vsscanf(const char *str, const char *fmt, aa_va_list *va) {
  aa_scan s;
  if (!str || !fmt || aa_scan_prepare(&s, fmt, va) < 0) return -1;
  int r = sscanf(str, s.fmt, SCAN_ARGS(s));
  aa_scan_finish(&s, r);
  return r;
}

int aa_vfscanf(FILE *f, const char *fmt, aa_va_list *va) {
  aa_scan s;
  if (!f || !fmt || aa_scan_prepare(&s, fmt, va) < 0) return -1;
  int r = fscanf(f, s.fmt, SCAN_ARGS(s));
  aa_scan_finish(&s, r);
  return r;
}

int aa_sscanf(const char *str, const char *fmt, aa_va_list *va) { return aa_vsscanf(str, fmt, va); }
