/* imports.c -- the import table the game's .so files are linked against
 *
 * Copyright (C) 2021 fgsfds, Andy Nguyen
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx imports.c)
 * Copyright (c) 2026 Yello4 (iOS port)
 * This software may be modified and distributed under the terms of the MIT
 * license. See LICENSE and THIRD_PARTY_NOTICES.md.
 *
 * Functions whose bionic and Darwin versions behave identically (same
 * arguments, same struct layouts, no variadics) are passed straight through
 * here. Everything else comes from the per-area tables (libc_shim.c,
 * pthread_shim.c, asset.c, opensles.c, gles_shim.m), which take priority.
 * The C++ runtime (std::, __cxa_*) is NOT here: libyoyo.so gets it from the
 * real libc++_shared.so that ships in the APK.
 */
#include <ctype.h>
#include <dirent.h>
#include <inttypes.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <math.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <sys/time.h>
#include <zlib.h>

#include "imports.h"
#include "libc_shim.h"
#include "log.h"

#define E(name, fn) { name, (uintptr_t)&(fn) }

static const DynLibFunction passthrough_table[] = {
  // memory
  E("malloc", malloc), E("calloc", calloc), E("realloc", realloc), E("free", free),
  E("valloc", valloc), E("aligned_alloc", aligned_alloc),

  // strings
  E("memchr", memchr), E("memcmp", memcmp), E("memcpy", memcpy), E("memmove", memmove),
  E("memset", memset), E("memmem", memmem), E("strcat", strcat), E("strchr", strchr),
  E("strcmp", strcmp), E("strcasecmp", strcasecmp), E("strcpy", strcpy), E("strdup", strdup),
  E("strndup", strndup), E("strlen", strlen), E("strnlen", strnlen), E("strncasecmp", strncasecmp),
  E("strncmp", strncmp), E("strncpy", strncpy), E("strncat", strncat), E("strrchr", strrchr),
  E("strstr", strstr), E("strcasestr", strcasestr), E("strpbrk", strpbrk), E("strspn", strspn),
  E("strcspn", strcspn), E("strtok", strtok), E("strtok_r", strtok_r), E("strsep", strsep),
  E("strerror", strerror), E("strerror_r", strerror_r), E("strcoll", strcoll), E("strxfrm", strxfrm),
  E("stpcpy", stpcpy), E("stpncpy", stpncpy), E("strlcpy", strlcpy), E("strlcat", strlcat),
  E("strsignal", strsignal), E("bzero", bzero), E("bcmp", bcmp), E("bcopy", bcopy), E("index", index),
  E("rindex", rindex), E("ffs", ffs),
  E("strtod", strtod), E("strtof", strtof), E("strtol", strtol), E("strtoll", strtoll),
  E("strtoul", strtoul), E("strtoull", strtoull), E("strtoimax", strtoimax), E("strtoumax", strtoumax),
  E("atoi", atoi), E("atol", atol), E("atoll", atoll), E("atof", atof),

  // ctype / wide (wchar_t and wint_t are 32-bit on both)
  E("isalnum", isalnum), E("isalpha", isalpha), E("isblank", isblank), E("iscntrl", iscntrl),
  E("isdigit", isdigit), E("isgraph", isgraph), E("islower", islower), E("isprint", isprint),
  E("ispunct", ispunct), E("isspace", isspace), E("isupper", isupper), E("isxdigit", isxdigit),
  E("isascii", isascii), E("toupper", toupper), E("tolower", tolower), E("toascii", toascii),
  E("iswalnum", iswalnum), E("iswalpha", iswalpha), E("iswblank", iswblank), E("iswcntrl", iswcntrl),
  E("iswdigit", iswdigit), E("iswgraph", iswgraph), E("iswlower", iswlower), E("iswprint", iswprint),
  E("iswpunct", iswpunct), E("iswspace", iswspace), E("iswupper", iswupper), E("iswxdigit", iswxdigit),
  E("towlower", towlower), E("towupper", towupper), E("iswctype", iswctype), E("wctype", wctype),
  E("wcslen", wcslen), E("wcscmp", wcscmp), E("wcsncmp", wcsncmp), E("wcscpy", wcscpy),
  E("wcsncpy", wcsncpy), E("wcscat", wcscat), E("wcsncat", wcsncat), E("wcschr", wcschr),
  E("wcsrchr", wcsrchr), E("wcsstr", wcsstr), E("wcsspn", wcsspn), E("wcscspn", wcscspn),
  E("wcspbrk", wcspbrk), E("wcsdup", wcsdup), E("wcsnlen", wcsnlen), E("wcscoll", wcscoll),
  E("wcsxfrm", wcsxfrm), E("wcstod", wcstod), E("wcstof", wcstof), E("wcstol", wcstol),
  E("wcstoll", wcstoll), E("wcstoul", wcstoul), E("wcstoull", wcstoull), E("wcsftime", wcsftime),
  E("wmemchr", wmemchr), E("wmemcmp", wmemcmp), E("wmemcpy", wmemcpy), E("wmemmove", wmemmove),
  E("wmemset", wmemset), E("wcwidth", wcwidth),

  // misc libc
  E("qsort", qsort), E("bsearch", bsearch), E("rand", rand), E("srand", srand), E("rand_r", rand_r),
  E("random", random), E("srandom", srandom), E("lrand48", lrand48), E("srand48", srand48),
  E("drand48", drand48), E("mrand48", mrand48), E("arc4random", arc4random),
  E("arc4random_buf", arc4random_buf), E("arc4random_uniform", arc4random_uniform),
  E("abs", abs), E("labs", labs), E("llabs", llabs), E("div", div), E("ldiv", ldiv), E("lldiv", lldiv),
  E("getenv", getenv), E("setenv", setenv), E("unsetenv", unsetenv), E("putenv", putenv),
  E("_exit", _exit), E("_Exit", _Exit),
  E("setjmp", setjmp), E("longjmp", longjmp), E("_setjmp", _setjmp), E("_longjmp", _longjmp),
  E("sigsetjmp", sigsetjmp), E("siglongjmp", siglongjmp),

  // unistd / fd level (same semantics, ints and size_t only)
  E("close", close), E("read", read), E("write", write), E("pread", pread), E("pwrite", pwrite),
  E("pread64", pread), E("pwrite64", pwrite), E("lseek", lseek), E("lseek64", lseek),
  E("fsync", fsync), E("fdatasync", fsync), E("ftruncate", ftruncate), E("ftruncate64", ftruncate),
  E("dup", dup), E("dup2", dup2), E("pipe", pipe), E("isatty", isatty), E("getcwd", getcwd),
  E("fchdir", fchdir), E("fchmod", fchmod), E("fchown", fchown), E("chown", chown),
  E("symlink", symlink), E("link", link), E("closedir", closedir), E("rewinddir", rewinddir),
  E("telldir", telldir), E("seekdir", seekdir), E("dirfd", dirfd), E("fdopendir", fdopendir),
  E("mkstemp", mkstemp), E("mkdtemp", mkdtemp), E("munmap", munmap), E("msync", msync),
  E("mlock", mlock), E("munlock", munlock), E("getpagesize", getpagesize),
  E("getpid", getpid), E("getppid", getppid), E("getuid", getuid), E("geteuid", geteuid),
  E("getgid", getgid), E("getegid", getegid), E("getpgid", getpgid), E("setsid", setsid),
  E("usleep", usleep), E("sleep", sleep), E("nanosleep", nanosleep), E("alarm", alarm),
  E("gethostname", gethostname), E("ttyname", ttyname),

  // time (struct tm and time_t match)
  E("time", time), E("clock", clock), E("difftime", difftime), E("mktime", mktime),
  E("timegm", timegm), E("gmtime", gmtime), E("gmtime_r", gmtime_r), E("localtime", localtime),
  E("localtime_r", localtime_r), E("strftime", strftime), E("strptime", strptime),
  E("asctime", asctime), E("asctime_r", asctime_r), E("ctime", ctime), E("ctime_r", ctime_r),
  E("tzset", tzset),

  // math (double / float only; long double variants differ and are omitted)
  E("acos", acos), E("acosf", acosf), E("asin", asin), E("asinf", asinf), E("atan", atan),
  E("atanf", atanf), E("atan2", atan2), E("atan2f", atan2f), E("cos", cos), E("cosf", cosf),
  E("sin", sin), E("sinf", sinf), E("tan", tan), E("tanf", tanf), E("cosh", cosh), E("coshf", coshf),
  E("sinh", sinh), E("sinhf", sinhf), E("tanh", tanh), E("tanhf", tanhf), E("acosh", acosh),
  E("acoshf", acoshf), E("asinh", asinh), E("asinhf", asinhf), E("atanh", atanh), E("atanhf", atanhf),
  E("exp", exp), E("expf", expf), E("exp2", exp2), E("exp2f", exp2f), E("expm1", expm1),
  E("expm1f", expm1f), E("log", log), E("logf", logf), E("log10", log10), E("log10f", log10f),
  E("log2", log2), E("log2f", log2f), E("log1p", log1p), E("log1pf", log1pf), E("logb", logb),
  E("logbf", logbf), E("ilogb", ilogb), E("ilogbf", ilogbf), E("pow", pow), E("powf", powf),
  E("sqrt", sqrt), E("sqrtf", sqrtf), E("cbrt", cbrt), E("cbrtf", cbrtf), E("hypot", hypot),
  E("hypotf", hypotf), E("ceil", ceil), E("ceilf", ceilf), E("floor", floor), E("floorf", floorf),
  E("fmod", fmod), E("fmodf", fmodf), E("round", round), E("roundf", roundf), E("lround", lround),
  E("lroundf", lroundf), E("llround", llround), E("llroundf", llroundf), E("trunc", trunc),
  E("truncf", truncf), E("rint", rint), E("rintf", rintf), E("lrint", lrint), E("lrintf", lrintf),
  E("llrint", llrint), E("llrintf", llrintf), E("nearbyint", nearbyint), E("nearbyintf", nearbyintf),
  E("fabs", fabs), E("fabsf", fabsf), E("fmin", fmin), E("fminf", fminf), E("fmax", fmax),
  E("fmaxf", fmaxf), E("fdim", fdim), E("fdimf", fdimf), E("fma", fma), E("fmaf", fmaf),
  E("frexp", frexp), E("frexpf", frexpf), E("ldexp", ldexp), E("ldexpf", ldexpf), E("modf", modf),
  E("modff", modff), E("scalbn", scalbn), E("scalbnf", scalbnf), E("scalbln", scalbln),
  E("scalblnf", scalblnf), E("copysign", copysign), E("copysignf", copysignf),
  E("nextafter", nextafter), E("nextafterf", nextafterf), E("remainder", remainder),
  E("remainderf", remainderf), E("remquo", remquo), E("remquof", remquof), E("erf", erf),
  E("erff", erff), E("erfc", erfc), E("erfcf", erfcf), E("tgamma", tgamma), E("tgammaf", tgammaf),
  E("lgamma", lgamma), E("lgammaf", lgammaf), E("nan", nan), E("nanf", nanf),

  // zlib (same API/ABI; iOS ships libz)
  E("zlibVersion", zlibVersion), E("crc32", crc32), E("adler32", adler32),
  E("deflateInit_", deflateInit_), E("deflateInit2_", deflateInit2_), E("deflate", deflate),
  E("deflateEnd", deflateEnd), E("deflateReset", deflateReset), E("deflateBound", deflateBound),
  E("inflateInit_", inflateInit_), E("inflateInit2_", inflateInit2_), E("inflate", inflate),
  E("inflateEnd", inflateEnd), E("inflateReset", inflateReset), E("compress", compress),
  E("compress2", compress2), E("compressBound", compressBound), E("uncompress", uncompress),
  E("zError", zError),
};

// math helpers bionic has and Darwin spells differently
static void sincos_fake(double x, double *s, double *c) { *s = sin(x); *c = cos(x); }
static void sincosf_fake(float x, float *s, float *c) { *s = sinf(x); *c = cosf(x); }
static int isinf_fake(double x) { return isinf(x); }
static int isnan_fake(double x) { return isnan(x); }
static int isinff_fake(float x) { return isinf(x); }
static int isnanf_fake(float x) { return isnan(x); }
static int finite_fake(double x) { return isfinite(x); }
static int finitef_fake(float x) { return isfinite(x); }
static int signbit_fake(double x) { return signbit(x) ? 1 : 0; }
static int fpclassify_fake(double x) {
  // bionic: FP_INFINITE 1, FP_NAN 2, FP_NORMAL 4, FP_SUBNORMAL 8, FP_ZERO 16
  switch (fpclassify(x)) {
    case FP_INFINITE: return 1; case FP_NAN: return 2; case FP_NORMAL: return 4;
    case FP_SUBNORMAL: return 8; default: return 16;
  }
}

static const DynLibFunction math_extra_table[] = {
  E("sincos", sincos_fake), E("sincosf", sincosf_fake), E("isinf", isinf_fake), E("isnan", isnan_fake),
  E("__isinf", isinf_fake), E("__isnan", isnan_fake), E("isinff", isinff_fake), E("isnanf", isnanf_fake),
  E("__isinff", isinff_fake), E("__isnanf", isnanf_fake), E("finite", finite_fake), E("finitef", finitef_fake),
  E("__isfinite", finite_fake), E("__isfinitef", finitef_fake), E("__signbit", signbit_fake),
  E("__fpclassifyd", fpclassify_fake), E("__fpclassify", fpclassify_fake),
};

// ---------------------------------------------------------------------------
// merged, sorted table
// ---------------------------------------------------------------------------

static DynLibFunction *g_table = NULL;
static size_t g_count = 0;

typedef struct { const DynLibFunction *f; size_t prio; } Ent;
static int cmp_ent(const void *a, const void *b) {
  const Ent *x = a, *y = b;
  int c = strcmp(x->f->symbol, y->f->symbol);
  if (c) return c;
  return (x->prio > y->prio) - (x->prio < y->prio);
}

void imports_build(void) {
  if (g_table) return;
  struct { const DynLibFunction *t; size_t n; } parts[] = {
    { libc_shim_table, libc_shim_count },
    { pthread_shim_table, pthread_shim_count },
    { asset_table, asset_count },
    { sles_table, sles_count },
    { gles_table, gles_count },
    { math_extra_table, sizeof(math_extra_table) / sizeof(math_extra_table[0]) },
    { passthrough_table, sizeof(passthrough_table) / sizeof(passthrough_table[0]) },
  };
  size_t total = 0;
  for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) total += parts[i].n;
  Ent *ents = malloc(total * sizeof(Ent));
  g_table = malloc(total * sizeof(DynLibFunction));
  size_t k = 0;
  for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
    for (size_t j = 0; j < parts[i].n; j++) { ents[k].f = &parts[i].t[j]; ents[k].prio = k; k++; }
  qsort(ents, total, sizeof(Ent), cmp_ent);
  g_count = 0;
  for (size_t i = 0; i < total; i++) {
    if (g_count && !strcmp(g_table[g_count - 1].symbol, ents[i].f->symbol)) continue; // first wins
    g_table[g_count++] = *ents[i].f;
  }
  free(ents);
  log_printf("imports: %zu entries in the import table", g_count);
}

static int cmp_name(const void *key, const void *elem) {
  return strcmp((const char *)key, ((const DynLibFunction *)elem)->symbol);
}

static uintptr_t table_lookup(const char *name) {
  const DynLibFunction *f = bsearch(name, g_table, g_count, sizeof(DynLibFunction), cmp_name);
  return f ? f->func : 0;
}

// fallback used by the loader after the table and the other modules
static uintptr_t fallback(const char *name) { return gles_lookup_dynamic(name); }

uintptr_t imports_lookup(const char *name) {
  if (!name) return 0;
  uintptr_t a = table_lookup(name);
  if (a) return a;
  for (so_module *m = so_first_module(); m; m = m->next) {
    a = so_symbol(m, name);
    if (a) return a;
  }
  return fallback(name);
}

int imports_link(so_module *mod) {
  // order: our tables (shims win), then the other loaded .so, then GL/EGL
  return so_resolve(mod, g_table, g_count, fallback);
}
