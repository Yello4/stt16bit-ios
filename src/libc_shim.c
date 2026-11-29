/* libc_shim.c -- bionic (Android libc) functions on top of iOS libc
 *
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx libc_shim.c)
 * Copyright (c) 2026 Yello4 (iOS port)
 * This software may be modified and distributed under the terms of the MIT
 * license. See LICENSE and THIRD_PARTY_NOTICES.md.
 *
 * Only functions whose behaviour or data layout differs between bionic and
 * Darwin live here; identical ones are passed straight through in imports.c.
 * Differences handled:
 *  - variadic functions (printf family, open, fcntl, ioctl, syscall) -- see
 *    abi_tramp.S / aa_format.c; open/fcntl/ioctl/syscall read their optional
 *    argument from a register, so here they are plain fixed-argument functions
 *  - errno numbering (Darwin ETIMEDOUT 60 vs Linux 110, EAGAIN 35 vs 11...)
 *  - open/fcntl/mmap flag bits and clock ids
 *  - struct layouts: stat, dirent, timeval (tv_usec 32-bit on Darwin),
 *    statvfs, utsname, mbstate_t (8 bytes vs 128 on Darwin!)
 *  - long double (128-bit on Android, 64-bit on Apple)
 *  - stdin/stdout/stderr (bionic __sF array) and Android-only paths
 */
#define _DARWIN_C_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/utsname.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#endif

#include "aa_format.h"
#include "bionic_compat.h"
#include "libc_shim.h"
#include "log.h"
#include "so_util.h"

// ---------------------------------------------------------------------------
// paths: Android locations the engine may hard-code -> our save directory
// ---------------------------------------------------------------------------

static char g_save_dir[1024] = ".";
static char g_game_dir[1024] = ".";

void shim_set_paths(const char *save_dir, const char *game_dir) {
  snprintf(g_save_dir, sizeof(g_save_dir), "%s", save_dir);
  snprintf(g_game_dir, sizeof(g_game_dir), "%s", game_dir);
}

const char *shim_save_dir(void) { return g_save_dir; }

static __thread char t_path[3][1200];
static __thread int t_path_i;

static const char *remap_path(const char *path) {
  if (!path) return path;
  static const char *prefixes[] = { "/data/data/", "/data/user/0/", "/sdcard/", "/storage/emulated/0/" };
  for (unsigned i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
    size_t n = strlen(prefixes[i]);
    if (strncmp(path, prefixes[i], n) == 0) {
      const char *rest = path + n;
      if (i < 2) { // skip the package name component
        const char *slash = strchr(rest, '/');
        rest = slash ? slash + 1 : "";
      }
      char *out = t_path[t_path_i++ % 3];
      snprintf(out, sizeof(t_path[0]), "%s/%s", g_save_dir, rest);
      return out;
    }
  }
  return path;
}

// ---------------------------------------------------------------------------
// errno (bionic: int *__errno(void))
// ---------------------------------------------------------------------------

static __thread int t_bionic_errno;

// Translate whatever the host left in errno, then clear it, so a later read
// only sees fresh errors: game code does "errno = 0; strtol(...); if (errno)",
// and Darwin never clears errno on success, so a stale value must not linger.
static int *errno_fake(void) {
  int e = errno;
  if (e) {
    t_bionic_errno = bc_errno_host_to_bionic(e);
    errno = 0;
  }
  return &t_bionic_errno;
}

// ---------------------------------------------------------------------------
// stack protector
// ---------------------------------------------------------------------------

uintptr_t stack_chk_guard_fake = (uintptr_t)SO_TLS_GUARD_VALUE;
static void stack_chk_fail_fake(void) {
  log_printf("*** stack smashing detected in game code ***");
  abort();
}

// ---------------------------------------------------------------------------
// stdio: bionic exports __sF[3] (struct size 152 on LP64) and, from API 23,
// the variables stdin/stdout/stderr. We hand out fake FILE objects and map
// them back to the real ones (writes to stdout/stderr also go to log.txt).
// ---------------------------------------------------------------------------

#define BIONIC_FILE_SIZE 152
uint8_t fake_sF[3][BIONIC_FILE_SIZE] __attribute__((aligned(16)));
FILE *fake_stdin = (FILE *)fake_sF[0];
FILE *fake_stdout = (FILE *)fake_sF[1];
FILE *fake_stderr = (FILE *)fake_sF[2];

static int fake_index(const void *f) {
  const uint8_t *p = f, *b = &fake_sF[0][0];
  if (p >= b && p < b + sizeof(fake_sF)) return (int)((p - b) / BIONIC_FILE_SIZE);
  return -1;
}
static FILE *F(FILE *f) {
  switch (fake_index(f)) {
    case 0: return stdin;
    case 1: return stdout;
    case 2: return stderr;
    default: return f;
  }
}
static int is_logged(FILE *f) { int i = fake_index(f); return i == 1 || i == 2; }

static void log_text(const char *prefix, const char *s, size_t n) {
  // collect partial lines so the log stays readable
  static __thread char line[1024];
  static __thread size_t used;
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '\n' || used >= sizeof(line) - 1) {
      line[used] = 0;
      log_printf("%s%s", prefix, line);
      used = 0;
      if (s[i] == '\n') continue;
    }
    line[used++] = s[i];
  }
}

static FILE *fopen_fake(const char *path, const char *mode) {
  path = remap_path(path);
  FILE *f = fopen(path, mode);
  if (!f) log_printf("fopen(%s, %s) failed: %s", path ? path : "(null)", mode ? mode : "", strerror(errno));
  return f;
}
static FILE *freopen_fake(const char *path, const char *mode, FILE *f) { return freopen(remap_path(path), mode, F(f)); }
static int fclose_fake(FILE *f) { if (fake_index(f) >= 0) return 0; return fclose(f); }
static size_t fread_fake(void *p, size_t s, size_t n, FILE *f) { return fread(p, s, n, F(f)); }
static size_t fwrite_fake(const void *p, size_t s, size_t n, FILE *f) {
  if (is_logged(f)) { log_text("[stdout] ", p, s * n); return n; }
  return fwrite(p, s, n, F(f));
}
static char *fgets_fake(char *s, int n, FILE *f) { return fgets(s, n, F(f)); }
static int fputs_fake(const char *s, FILE *f) {
  if (is_logged(f)) { log_text("[stdout] ", s, strlen(s)); return 0; }
  return fputs(s, F(f));
}
static int fputc_fake(int c, FILE *f) {
  if (is_logged(f)) { char ch = (char)c; log_text("[stdout] ", &ch, 1); return c; }
  return fputc(c, F(f));
}
static int getc_fake(FILE *f) { return getc(F(f)); }
static int fgetc_fake(FILE *f) { return fgetc(F(f)); }
static int ungetc_fake(int c, FILE *f) { return ungetc(c, F(f)); }
static int fseek_fake(FILE *f, long o, int w) { return fseek(F(f), o, w); }
static int fseeko_fake(FILE *f, off_t o, int w) { return fseeko(F(f), o, w); }
static long ftell_fake(FILE *f) { return ftell(F(f)); }
static off_t ftello_fake(FILE *f) { return ftello(F(f)); }
static void rewind_fake(FILE *f) { rewind(F(f)); }
static int fflush_fake(FILE *f) { return f ? fflush(F(f)) : fflush(NULL); }
static int ferror_fake(FILE *f) { return ferror(F(f)); }
static int feof_fake(FILE *f) { return feof(F(f)); }
static void clearerr_fake(FILE *f) { clearerr(F(f)); }
static int fileno_fake(FILE *f) { return fileno(F(f)); }
static int setvbuf_fake(FILE *f, char *b, int mode, size_t sz) {
  // bionic: _IOFBF 0, _IOLBF 1, _IONBF 2 (Darwin: 0, 1, 2 as well)
  return setvbuf(F(f), b, mode, sz);
}
static void setbuf_fake(FILE *f, char *b) { setbuf(F(f), b); }
static int fgetpos_fake(FILE *f, fpos_t *p) { return fgetpos(F(f), p); }
static int fsetpos_fake(FILE *f, const fpos_t *p) { return fsetpos(F(f), p); }
static ssize_t getline_fake(char **l, size_t *n, FILE *f) { return getline(l, n, F(f)); }
static ssize_t getdelim_fake(char **l, size_t *n, int d, FILE *f) { return getdelim(l, n, d, F(f)); }
static int puts_fake(const char *s) { log_printf("[stdout] %s", s ? s : "(null)"); return 1; }
static int putchar_fake(int c) { char ch = (char)c; log_text("[stdout] ", &ch, 1); return c; }
static void perror_fake(const char *s) { log_printf("[perror] %s: %s", s ? s : "", strerror(errno)); }
static FILE *tmpfile_fake(void) {
  char path[1200];
  snprintf(path, sizeof(path), "%s/.tmpXXXXXX", g_save_dir);
  int fd = mkstemp(path);
  if (fd < 0) return NULL;
  unlink(path);
  return fdopen(fd, "w+");
}

// printf family entry points (from abi_tramp.S, or with an Android va_list)
static void write_formatted(FILE *f, const char *fmt, aa_va_list *va, int *ret) {
  char small[1024];
  aa_va_list copy = *va;
  int n = aa_vsnprintf(small, sizeof(small), fmt, &copy);
  const char *text = small;
  char *big = NULL;
  if (n >= (int)sizeof(small)) { if (aa_vasprintf(&big, fmt, va) >= 0) text = big; }
  if (n > 0) {
    if (!f || is_logged(f)) log_text("[stdout] ", text, (size_t)n);
    else fwrite(text, 1, (size_t)n, F(f));
  }
  free(big);
  *ret = n;
}
int aa_printf(const char *fmt, aa_va_list *va) { int r; write_formatted(NULL, fmt, va, &r); return r; }
int aa_fprintf(FILE *f, const char *fmt, aa_va_list *va) { int r; write_formatted(f, fmt, va, &r); return r; }
int aa_dprintf(int fd, const char *fmt, aa_va_list *va) {
  char *s = NULL;
  int n = aa_vasprintf(&s, fmt, va);
  if (n > 0) { if (fd == 1 || fd == 2) log_text("[stdout] ", s, (size_t)n); else n = (int)write(fd, s, (size_t)n); }
  free(s);
  return n;
}
int aa_fscanf(FILE *f, const char *fmt, aa_va_list *va) { return aa_vfscanf(F(f), fmt, va); }
int aa_syslog(int prio, const char *fmt, aa_va_list *va) {
  char buf[1024];
  aa_vsnprintf(buf, sizeof(buf), fmt, va);
  log_printf("[syslog %d] %s", prio, buf);
  return 0;
}
static int vprintf_fake(const char *fmt, aa_va_list *va) { return aa_printf(fmt, va); }
static int vfprintf_fake(FILE *f, const char *fmt, aa_va_list *va) { return aa_fprintf(f, fmt, va); }
static int vsnprintf_fake(char *b, size_t n, const char *fmt, aa_va_list *va) { return aa_vsnprintf(b, n, fmt, va); }
static int vsprintf_fake(char *b, const char *fmt, aa_va_list *va) { return aa_vsnprintf(b, (size_t)1 << 30, fmt, va); }
static int vasprintf_fake(char **o, const char *fmt, aa_va_list *va) { return aa_vasprintf(o, fmt, va); }
static int vsscanf_fake(const char *s, const char *fmt, aa_va_list *va) { return aa_vsscanf(s, fmt, va); }
static int vfscanf_fake(FILE *f, const char *fmt, aa_va_list *va) { return aa_vfscanf(F(f), fmt, va); }
static int vdprintf_fake(int fd, const char *fmt, aa_va_list *va) { return aa_dprintf(fd, fmt, va); }
static int vsnprintf_chk_fake(char *s, size_t maxlen, int flag, size_t slen, const char *fmt, aa_va_list *va) {
  (void)flag; (void)slen; return aa_vsnprintf(s, maxlen, fmt, va);
}
static int vsprintf_chk_fake(char *s, int flag, size_t slen, const char *fmt, aa_va_list *va) {
  (void)flag; return aa_vsnprintf(s, slen ? slen : (size_t)1 << 30, fmt, va);
}

// ---------------------------------------------------------------------------
// Android log
// ---------------------------------------------------------------------------

static const char *prio_name(int p) {
  static const char *n[] = { "?", "?", "V", "D", "I", "W", "E", "F", "S" };
  return (p >= 0 && p <= 8) ? n[p] : "?";
}
static int android_log_write_fake(int prio, const char *tag, const char *text) {
  log_printf("[%s/%s] %s", prio_name(prio), tag ? tag : "", text ? text : "");
  return 1;
}
static int android_log_vprint_fake(int prio, const char *tag, const char *fmt, aa_va_list *va) {
  char buf[2048];
  aa_vsnprintf(buf, sizeof(buf), fmt, va);
  return android_log_write_fake(prio, tag, buf);
}
int aa_android_log_print(int prio, const char *tag, const char *fmt, aa_va_list *va) {
  return android_log_vprint_fake(prio, tag, fmt, va);
}
int aa_android_log_assert(const char *cond, const char *tag, const char *fmt, aa_va_list *va) {
  char buf[2048] = "";
  if (fmt) aa_vsnprintf(buf, sizeof(buf), fmt, va);
  log_printf("[ASSERT/%s] %s %s", tag ? tag : "", cond ? cond : "", buf);
  abort();
}
static int android_log_buf_write_fake(int buf, int prio, const char *tag, const char *text) {
  (void)buf; return android_log_write_fake(prio, tag, text);
}
static int android_log_is_loggable_fake(int prio, const char *tag, int def) { (void)prio; (void)tag; (void)def; return 1; }

// ---------------------------------------------------------------------------
// fortify (_chk) wrappers: ignore the object size like the Switch port
// ---------------------------------------------------------------------------

static void *memcpy_chk(void *d, const void *s, size_t n, size_t dl) { (void)dl; return memcpy(d, s, n); }
static void *memmove_chk(void *d, const void *s, size_t n, size_t dl) { (void)dl; return memmove(d, s, n); }
static void *memset_chk(void *d, int c, size_t n, size_t dl) { (void)dl; return memset(d, c, n); }
static char *strcat_chk(char *d, const char *s, size_t dl) { (void)dl; return strcat(d, s); }
static char *strncat_chk(char *d, const char *s, size_t n, size_t dl) { (void)dl; return strncat(d, s, n); }
static char *strcpy_chk(char *d, const char *s, size_t dl) { (void)dl; return strcpy(d, s); }
static char *stpcpy_chk(char *d, const char *s, size_t dl) { (void)dl; return stpcpy(d, s); }
static char *strncpy_chk(char *d, const char *s, size_t n, size_t dl) { (void)dl; return strncpy(d, s, n); }
static char *strncpy_chk2(char *d, const char *s, size_t n, size_t dl, size_t sl) { (void)dl; (void)sl; return strncpy(d, s, n); }
static size_t strlen_chk(const char *s, size_t sl) { (void)sl; return strlen(s); }
static char *strchr_chk(const char *s, int c, size_t sl) { (void)sl; return strchr(s, c); }
static char *strrchr_chk(const char *s, int c, size_t sl) { (void)sl; return strrchr(s, c); }
static size_t strlcpy_chk(char *d, const char *s, size_t n, size_t dl) { (void)dl; return strlcpy(d, s, n); }
static size_t strlcat_chk(char *d, const char *s, size_t n, size_t dl) { (void)dl; return strlcat(d, s, n); }
static void *memchr_chk(const void *s, int c, size_t n, size_t sl) { (void)sl; return memchr(s, c, n); }
static ssize_t read_chk(int fd, void *b, size_t n, size_t bl) { (void)bl; return read(fd, b, n); }
static char *fgets_chk(char *s, int n, FILE *f, size_t sl) { (void)sl; return fgets(s, n, F(f)); }
static size_t fread_chk(void *p, size_t s, size_t n, FILE *f, size_t bl) { (void)bl; return fread(p, s, n, F(f)); }
static void fd_chk_noop(int fd, size_t sz) { (void)fd; (void)sz; }

// ---------------------------------------------------------------------------
// files
// ---------------------------------------------------------------------------

static int open_fake(const char *path, int flags, int mode) {
  path = remap_path(path);
  int fd = open(path, bc_open_flags_to_host(flags), (mode_t)((flags & 0100) ? mode : 0));
  if (fd < 0 && (flags & 0100)) log_printf("open(%s, create) failed: %s", path, strerror(errno));
  return fd;
}
static int open_2_fake(const char *path, int flags) { return open_fake(path, flags, 0); }
static int openat_fake(int dirfd, const char *path, int flags, int mode) {
  if (dirfd == -100 /* Linux AT_FDCWD */) dirfd = AT_FDCWD;
  return openat(dirfd, remap_path(path), bc_open_flags_to_host(flags), (mode_t)((flags & 0100) ? mode : 0));
}
static int openat_2_fake(int dirfd, const char *path, int flags) { return openat_fake(dirfd, path, flags, 0); }
static int creat_fake(const char *path, int mode) { return open(remap_path(path), O_CREAT | O_WRONLY | O_TRUNC, (mode_t)mode); }

static int fcntl_fake(int fd, int cmd, long arg) {
  int hc = bc_fcntl_cmd_to_host(cmd);
  if (hc < 0) { errno = EINVAL; return -1; }
  if (cmd == 4 /* F_SETFL */) return fcntl(fd, F_SETFL, bc_open_flags_to_host((int)arg));
  if (cmd == 3 /* F_GETFL */) { int r = fcntl(fd, F_GETFL); return r < 0 ? r : bc_open_flags_to_linux(r); }
  if (cmd >= 5 && cmd <= 7) { errno = ENOSYS; return -1; } // struct flock layouts differ; unused
  return fcntl(fd, hc, (int)arg);
}
static int ioctl_fake(int fd, unsigned long req, void *arg) {
  (void)fd; (void)arg;
  log_printf("ioctl(%d, 0x%lx) not supported", fd, req);
  errno = ENOTTY;
  return -1;
}

static int unlink_fake(const char *p) { return unlink(remap_path(p)); }
static int unlinkat_fake(int d, const char *p, int fl) {
  if (d == -100) d = AT_FDCWD;
  return unlinkat(d, remap_path(p), (fl & 0x200) ? AT_REMOVEDIR : 0);
}
static int access_fake(const char *p, int m) { return access(remap_path(p), m); }
static int faccessat_fake(int d, const char *p, int m, int fl) { (void)fl; if (d == -100) d = AT_FDCWD; return faccessat(d, remap_path(p), m, 0); }
static int mkdir_fake(const char *p, int m) { return mkdir(remap_path(p), (mode_t)m); }
static int mkdirat_fake(int d, const char *p, int m) { if (d == -100) d = AT_FDCWD; return mkdirat(d, remap_path(p), (mode_t)m); }
static int rmdir_fake(const char *p) { return rmdir(remap_path(p)); }
static int remove_fake(const char *p) { return remove(remap_path(p)); }
static int rename_fake(const char *a, const char *b) {
  const char *ra = remap_path(a);
  char keep[1200];
  snprintf(keep, sizeof(keep), "%s", ra);
  return rename(keep, remap_path(b));
}
static int renameat_fake(int da, const char *a, int db, const char *b) {
  (void)da; (void)db; return rename_fake(a, b);
}
static int chdir_fake(const char *p) { return chdir(remap_path(p)); }
static int chmod_fake(const char *p, int m) { return chmod(remap_path(p), (mode_t)m); }
static int fchmodat_fake(int d, const char *p, int m, int f) { (void)d; (void)f; return chmod(remap_path(p), (mode_t)m); }
static int truncate_fake(const char *p, off_t l) { return truncate(remap_path(p), l); }
static ssize_t readlink_fake(const char *p, char *b, size_t n) { return readlink(remap_path(p), b, n); }
static char *realpath_fake(const char *p, char *out) {
  p = remap_path(p);
  char *r = realpath(p, out);
  if (!r) { // bionic returns a path even for missing leaf in some versions; mimic best effort
    if (!out) out = malloc(4096);
    if (!out) return NULL;
    snprintf(out, 4096, "%s", p);
    r = out;
  }
  return r;
}

// struct stat, bionic arm64 layout
struct bionic_timespec { int64_t tv_sec; int64_t tv_nsec; };
struct bionic_stat {
  uint64_t st_dev; uint64_t st_ino; uint32_t st_mode; uint32_t st_nlink;
  uint32_t st_uid; uint32_t st_gid; uint64_t st_rdev; uint64_t __pad1;
  int64_t st_size; int32_t st_blksize; int32_t __pad2; int64_t st_blocks;
  struct bionic_timespec st_atim, st_mtim, st_ctim;
  uint32_t __unused4, __unused5;
};
_Static_assert(sizeof(struct bionic_stat) == 128, "bionic stat is 128 bytes");

static void conv_stat(const struct stat *in, struct bionic_stat *o) {
  memset(o, 0, sizeof(*o));
  o->st_dev = (uint64_t)in->st_dev;
  o->st_ino = (uint64_t)in->st_ino;
  o->st_mode = in->st_mode; // S_IF* type bits and permission bits match
  o->st_nlink = in->st_nlink;
  o->st_uid = in->st_uid;
  o->st_gid = in->st_gid;
  o->st_rdev = (uint64_t)in->st_rdev;
  o->st_size = in->st_size;
  o->st_blksize = in->st_blksize;
  o->st_blocks = in->st_blocks;
#ifdef __APPLE__
  o->st_atim.tv_sec = in->st_atimespec.tv_sec; o->st_atim.tv_nsec = in->st_atimespec.tv_nsec;
  o->st_mtim.tv_sec = in->st_mtimespec.tv_sec; o->st_mtim.tv_nsec = in->st_mtimespec.tv_nsec;
  o->st_ctim.tv_sec = in->st_ctimespec.tv_sec; o->st_ctim.tv_nsec = in->st_ctimespec.tv_nsec;
#else
  o->st_atim.tv_sec = in->st_atim.tv_sec; o->st_atim.tv_nsec = in->st_atim.tv_nsec;
  o->st_mtim.tv_sec = in->st_mtim.tv_sec; o->st_mtim.tv_nsec = in->st_mtim.tv_nsec;
  o->st_ctim.tv_sec = in->st_ctim.tv_sec; o->st_ctim.tv_nsec = in->st_ctim.tv_nsec;
#endif
}
static int stat_fake(const char *p, struct bionic_stat *o) {
  struct stat s; int r = stat(remap_path(p), &s); if (r == 0) conv_stat(&s, o); return r;
}
static int lstat_fake(const char *p, struct bionic_stat *o) {
  struct stat s; int r = lstat(remap_path(p), &s); if (r == 0) conv_stat(&s, o); return r;
}
static int fstat_fake(int fd, struct bionic_stat *o) {
  struct stat s; int r = fstat(fd, &s); if (r == 0) conv_stat(&s, o); return r;
}
static int fstatat_fake(int d, const char *p, struct bionic_stat *o, int fl) {
  struct stat s;
  if (d == -100) d = AT_FDCWD;
  int r = fstatat(d, remap_path(p), &s, (fl & 0x100) ? AT_SYMLINK_NOFOLLOW : 0);
  if (r == 0) conv_stat(&s, o);
  return r;
}

// statvfs/statfs: report plenty of free space (an all-zero answer reads as a
// full disk and can block saving)
struct bionic_statvfs {
  unsigned long f_bsize, f_frsize;
  uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree, f_favail;
  unsigned long f_fsid, f_flag, f_namemax;
  uint32_t __reserved[6];
};
static int statvfs_fake(const char *p, void *buf) {
  (void)p;
  struct bionic_statvfs *s = buf;
  memset(s, 0, sizeof(*s));
  s->f_bsize = s->f_frsize = 4096;
  s->f_blocks = s->f_bfree = s->f_bavail = 4ull * 1024 * 1024; // 16 GB
  s->f_files = s->f_ffree = s->f_favail = 1u << 20;
  s->f_namemax = 255;
  return 0;
}
static int fstatvfs_fake(int fd, void *buf) { (void)fd; return statvfs_fake(NULL, buf); }
static int statfs_fake(const char *p, void *buf) { (void)p; memset(buf, 0, 120); ((uint64_t *)buf)[1] = 4096; ((uint64_t *)buf)[2] = ((uint64_t *)buf)[3] = ((uint64_t *)buf)[4] = 4ull << 20; return 0; }
static int fstatfs_fake(int fd, void *buf) { (void)fd; return statfs_fake(NULL, buf); }

// dirent, bionic layout (dirent64)
struct bionic_dirent { uint64_t d_ino; int64_t d_off; uint16_t d_reclen; uint8_t d_type; char d_name[256]; };
static DIR *opendir_fake(const char *p) { return opendir(remap_path(p)); }
static struct bionic_dirent *readdir_fake(DIR *d) {
  static __thread struct bionic_dirent out;
  struct dirent *e = readdir(d);
  if (!e) return NULL;
  memset(&out, 0, sizeof(out));
  out.d_ino = (uint64_t)e->d_ino;
  out.d_reclen = (uint16_t)sizeof(out);
  out.d_type = e->d_type; // DT_* values match
  snprintf(out.d_name, sizeof(out.d_name), "%s", e->d_name);
  return &out;
}
static int readdir_r_fake(DIR *d, struct bionic_dirent *entry, struct bionic_dirent **result) {
  struct bionic_dirent *e = readdir_fake(d);
  if (!e) { *result = NULL; return 0; }
  *entry = *e;
  *result = entry;
  return 0;
}
static int scandir_fake(void) { errno = ENOSYS; return -1; } // struct layouts make this awkward; unused

// mmap
static void *mmap_fake(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
  if (prot & PROT_EXEC) {
    log_printf("mmap with PROT_EXEC refused (len %zu)", len);
    errno = EACCES;
    return MAP_FAILED;
  }
  void *r = mmap(addr, len, prot, bc_mmap_flags_to_host(flags), fd, off);
  return r;
}
static int mprotect_fake(void *a, size_t l, int prot) {
  if (prot & PROT_EXEC) { log_printf("mprotect PROT_EXEC on %p ignored", a); prot &= ~PROT_EXEC; }
  return mprotect(a, l, prot);
}
static int madvise_fake(void *a, size_t l, int adv) { (void)a; (void)l; (void)adv; return 0; }

// ---------------------------------------------------------------------------
// time
// ---------------------------------------------------------------------------

static int clock_gettime_fake(int clk, struct timespec *ts) { return clock_gettime((clockid_t)bc_clock_to_host(clk), ts); }
static int clock_getres_fake(int clk, struct timespec *ts) { return clock_getres((clockid_t)bc_clock_to_host(clk), ts); }
static int clock_nanosleep_fake(int clk, int flags, const struct timespec *req, struct timespec *rem) {
  if (flags & 1 /* TIMER_ABSTIME */) {
    struct timespec now;
    clock_gettime((clockid_t)bc_clock_to_host(clk), &now);
    struct timespec rel = { req->tv_sec - now.tv_sec, req->tv_nsec - now.tv_nsec };
    if (rel.tv_nsec < 0) { rel.tv_nsec += 1000000000; rel.tv_sec--; }
    if (rel.tv_sec < 0) return 0;
    return nanosleep(&rel, NULL) == 0 ? 0 : bc_errno_host_to_bionic(errno);
  }
  return nanosleep(req, rem) == 0 ? 0 : bc_errno_host_to_bionic(errno);
}
struct bionic_timeval { int64_t tv_sec; int64_t tv_usec; };
static int gettimeofday_fake(struct bionic_timeval *tv, void *tz) {
  struct timeval t;
  int r = gettimeofday(&t, tz);
  if (r == 0 && tv) { tv->tv_sec = t.tv_sec; tv->tv_usec = t.tv_usec; }
  return r;
}
static int utimes_fake(const char *p, const struct bionic_timeval *tv) {
  struct timeval t[2];
  if (tv) { for (int i = 0; i < 2; i++) { t[i].tv_sec = tv[i].tv_sec; t[i].tv_usec = (int)tv[i].tv_usec; } }
  return utimes(remap_path(p), tv ? t : NULL);
}
static int utimensat_fake(int d, const char *p, const void *ts, int fl) { (void)d; (void)p; (void)ts; (void)fl; return 0; }
static int futimens_fake(int fd, const void *ts) { (void)fd; (void)ts; return 0; }

// ---------------------------------------------------------------------------
// process / system
// ---------------------------------------------------------------------------

static int gettid_fake(void) {
  uint64_t tid = 0;
  pthread_threadid_np(NULL, &tid);
  return (int)(tid & 0x7fffffff);
}
static long syscall_fake(long n, long a, long b, long c, long d, long e, long f) {
  (void)b; (void)c; (void)d; (void)e; (void)f;
  switch (n) {
    case 178: return gettid_fake();         // gettid
    case 172: return getpid();              // getpid
    case 278: {                             // getrandom(buf, len, flags)
      arc4random_buf((void *)a, (size_t)b);
      return b;
    }
    default:
      log_printf("syscall(%ld) not supported", n);
      errno = ENOSYS;
      return -1;
  }
}
static int prctl_fake(int opt, unsigned long a2, unsigned long a3, unsigned long a4, unsigned long a5) {
  (void)a3; (void)a4; (void)a5;
  if (opt == 15 /* PR_SET_NAME */ && a2) pthread_setname_np((const char *)a2);
  return 0;
}
static unsigned long getauxval_fake(unsigned long type) {
  if (type == 16) // AT_HWCAP: fp, asimd, aes, pmull, sha1, sha2, crc32, atomics
    return 1 | 2 | 8 | 16 | 32 | 64 | 128 | 256;
  if (type == 6) return (unsigned long)getpagesize(); // AT_PAGESZ
  return 0;
}

static long sysconf_fake(int name) {
  switch (name) {
    case 0x27: case 0x28: return getpagesize();                       // _SC_PAGESIZE/_SC_PAGE_SIZE
    case 0x60: return sysconf(_SC_NPROCESSORS_CONF);                   // _SC_NPROCESSORS_CONF
    case 0x61: return sysconf(_SC_NPROCESSORS_ONLN);                   // _SC_NPROCESSORS_ONLN
    case 0x62: return sysconf(_SC_PHYS_PAGES);                         // _SC_PHYS_PAGES
    case 0x63: return sysconf(_SC_PHYS_PAGES) / 2;                     // _SC_AVPHYS_PAGES
    case 0x06: return 100;                                             // _SC_CLK_TCK
    case 0x07: return 1024;                                            // _SC_OPEN_MAX
    case 0x00: return 131072;                                          // _SC_ARG_MAX
    default:
      log_printf("sysconf(%d) unknown -> -1", name);
      errno = EINVAL;
      return -1;
  }
}

static int system_property_get_fake(const char *name, char *value) {
  // Android limit is 92 bytes (PROP_VALUE_MAX)
  value[0] = 0;
  if (!name) return 0;
  if (!strcmp(name, "ro.build.version.sdk")) strcpy(value, "29");
  else if (!strcmp(name, "ro.build.version.release")) strcpy(value, "10");
  else if (!strcmp(name, "ro.product.model")) strcpy(value, "iPhone");
  else if (!strcmp(name, "ro.product.manufacturer")) strcpy(value, "Apple");
  else if (!strcmp(name, "ro.product.cpu.abi")) strcpy(value, "arm64-v8a");
  else if (strstr(name, "locale")) strcpy(value, "en-US");
  else if (strstr(name, "language")) strcpy(value, "en");
  else if (strstr(name, "country") || strstr(name, "region")) strcpy(value, "US");
  return (int)strlen(value);
}
static const void *system_property_find_fake(const char *name) { (void)name; return NULL; }

struct bionic_utsname { char sysname[65], nodename[65], release[65], version[65], machine[65], domainname[65]; };
static int uname_fake(struct bionic_utsname *u) {
  memset(u, 0, sizeof(*u));
  strcpy(u->sysname, "Linux");
  strcpy(u->nodename, "localhost");
  strcpy(u->release, "4.19.0");
  strcpy(u->version, "#1 SMP PREEMPT");
  strcpy(u->machine, "aarch64");
  strcpy(u->domainname, "(none)");
  return 0;
}

static void android_set_abort_message_fake(const char *msg) { log_printf("abort message: %s", msg ? msg : "(null)"); }
static int cxa_atexit_fake(void (*fn)(void *), void *arg, void *dso) { (void)fn; (void)arg; (void)dso; return 0; }
static int cxa_finalize_fake(void *dso) { (void)dso; return 0; }
static int atexit_fake(void (*fn)(void)) { (void)fn; return 0; }
static int register_atfork_fake(void *a, void *b, void *c, void *d) { (void)a; (void)b; (void)c; (void)d; return 0; }
static int cxa_thread_atexit_impl_fake(void (*fn)(void *), void *arg, void *dso) { (void)fn; (void)arg; (void)dso; return 0; }
static void exit_fake(int code) {
  log_printf("game called exit(%d)", code);
  exit(code);
}
static void abort_fake(void) {
  log_printf("game called abort()");
  abort();
}
// signal handlers: bionic struct sigaction differs and we want our own crash
// handler to keep running, so installs are acknowledged but ignored.
static int sigaction_fake(int sig, const void *act, void *old) {
  (void)act;
  if (old) memset(old, 0, 32);
  if (act) log_printf("sigaction(%d) install ignored (crash handler stays)", sig);
  return 0;
}
static void *signal_fake(int sig, void *h) { (void)sig; (void)h; return NULL; }
static int raise_fake(int sig) {
  int hs = bc_signal_to_host(sig);
  log_printf("raise(%d)", sig);
  if (hs == SIGABRT) abort();
  return 0;
}
static int kill_fake(int pid, int sig) { (void)pid; (void)sig; return 0; }
static int sigprocmask_fake(int how, const void *set, void *old) { (void)how; (void)set; if (old) memset(old, 0, 8); return 0; }
static int pthread_sigmask_fake(int how, const void *set, void *old) { return sigprocmask_fake(how, set, old); }
static int sigemptyset_fake(void *set) { memset(set, 0, 8); return 0; }
static int sigfillset_fake(void *set) { memset(set, 0xff, 8); return 0; }
static int sigaddset_fake(void *set, int s) { if (s > 0 && s <= 64) ((uint64_t *)set)[0] |= 1ull << (s - 1); return 0; }
static int sigdelset_fake(void *set, int s) { if (s > 0 && s <= 64) ((uint64_t *)set)[0] &= ~(1ull << (s - 1)); return 0; }
static int sigismember_fake(const void *set, int s) { return (s > 0 && s <= 64) ? (int)((((const uint64_t *)set)[0] >> (s - 1)) & 1) : 0; }
static int sigaltstack_fake(const void *ss, void *old) { (void)ss; if (old) memset(old, 0, 24); return 0; }

struct bionic_rlimit { uint64_t cur, max; };
static int getrlimit_fake(int res, struct bionic_rlimit *r) {
  (void)res; r->cur = r->max = (uint64_t)-1;
  if (res == 3 /* RLIMIT_STACK */) r->cur = r->max = 16u << 20;
  if (res == 7 /* RLIMIT_NOFILE */) r->cur = r->max = 1024;
  return 0;
}
static int setrlimit_fake(int res, const struct bionic_rlimit *r) { (void)res; (void)r; return 0; }
static int getrusage_fake(int who, void *u) { (void)who; memset(u, 0, 144); return 0; }
static int sched_getcpu_fake(void) { return 0; }
static int sched_setaffinity_fake(int pid, size_t sz, const void *set) { (void)pid; (void)sz; (void)set; return 0; }
static int sched_getaffinity_fake(int pid, size_t sz, void *set) {
  (void)pid;
  memset(set, 0, sz);
  long n = sysconf(_SC_NPROCESSORS_ONLN);
  for (long i = 0; i < n && i < (long)sz * 8; i++) ((uint8_t *)set)[i / 8] |= (uint8_t)(1 << (i % 8));
  return 0;
}
static int setpriority_fake(int a, int b, int c) { (void)a; (void)b; (void)c; return 0; }
static int getpriority_fake(int a, int b) { (void)a; (void)b; return 0; }

// memory
static void *memalign_fake(size_t align, size_t size) {
  void *p = NULL;
  if (align < sizeof(void *)) align = sizeof(void *);
  return posix_memalign(&p, align, size) == 0 ? p : NULL;
}
static int posix_memalign_fake(void **out, size_t align, size_t size) {
  if (align < sizeof(void *)) align = sizeof(void *);
  int r = posix_memalign(out, align, size);
  return r ? bc_errno_host_to_bionic(r) : 0;
}
static size_t malloc_usable_size_fake(const void *p) {
#ifdef __APPLE__
  return p ? malloc_size(p) : 0;
#else
  (void)p; return 0;
#endif
}
static void *pvalloc_fake(size_t n) { size_t ps = (size_t)getpagesize(); return memalign_fake(ps, (n + ps - 1) & ~(ps - 1)); }
struct bionic_mallinfo { size_t v[10]; };
static struct bionic_mallinfo mallinfo_fake(void) { struct bionic_mallinfo m; memset(&m, 0, sizeof(m)); return m; }

// ---------------------------------------------------------------------------
// long double (binary128 on Android)
// ---------------------------------------------------------------------------

static aa_f128v strtold_fake(const char *s, char **end) { return aa_f128_to_vec(aa_double_to_f128(strtod(s, end))); }
static aa_f128v strtold_l_fake(const char *s, char **end, void *loc) { (void)loc; return strtold_fake(s, end); }
static aa_f128v wcstold_fake(const wchar_t *s, wchar_t **end) { return aa_f128_to_vec(aa_double_to_f128(wcstod(s, end))); }

// ---------------------------------------------------------------------------
// locale and ctype
// ---------------------------------------------------------------------------

// bionic's legacy ctype table: _ctype_ points at a 257-entry table indexed
// by (c + 1), so EOF (-1) maps to entry 0.
static char ctype_table[257];
const char *ctype_ptr = ctype_table;
static void ctype_init(void) {
  for (int c = 0; c < 256; c++) {
    char v = 0;
    if (c >= 'A' && c <= 'Z') v |= 0x01;
    if (c >= 'a' && c <= 'z') v |= 0x02;
    if (c >= '0' && c <= '9') v |= 0x04;
    if (c == ' ' || (c >= '\t' && c <= '\r')) v |= 0x08;
    if ((c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126)) v |= 0x10;
    if (c < 32 || c == 127) v |= 0x20;
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) v |= 0x40;
    if (c == ' ') v |= (char)0x80;
    ctype_table[c + 1] = v;
  }
}

static void *newlocale_fake(int mask, const char *loc, void *base) { (void)mask; (void)loc; (void)base; return (void *)0x10c; }
static void freelocale_fake(void *l) { (void)l; }
static void *uselocale_fake(void *l) { (void)l; return (void *)0x10c; }
static void *duplocale_fake(void *l) { (void)l; return (void *)0x10c; }
static char *setlocale_fake(int cat, const char *loc) { (void)cat; (void)loc; return (char *)"C"; }
static size_t ctype_get_mb_cur_max_fake(void) { return 4; } // UTF-8, like Android

#define W_L(fn, T) static int fn##_l_fake(T c, void *loc) { (void)loc; return fn(c); }
W_L(isalpha, int) W_L(isdigit, int) W_L(islower, int) W_L(isupper, int) W_L(isxdigit, int)
W_L(isspace, int) W_L(isprint, int) W_L(ispunct, int) W_L(iscntrl, int) W_L(isalnum, int)
W_L(isblank, int) W_L(isgraph, int) W_L(toupper, int) W_L(tolower, int)
W_L(iswalpha, wint_t) W_L(iswblank, wint_t) W_L(iswcntrl, wint_t) W_L(iswdigit, wint_t)
W_L(iswlower, wint_t) W_L(iswprint, wint_t) W_L(iswpunct, wint_t) W_L(iswspace, wint_t)
W_L(iswupper, wint_t) W_L(iswxdigit, wint_t) W_L(iswalnum, wint_t) W_L(iswgraph, wint_t)
static wint_t towlower_l_fake(wint_t c, void *l) { (void)l; return towlower(c); }
static wint_t towupper_l_fake(wint_t c, void *l) { (void)l; return towupper(c); }
static int strcoll_l_fake(const char *a, const char *b, void *l) { (void)l; return strcoll(a, b); }
static size_t strxfrm_l_fake(char *d, const char *s, size_t n, void *l) { (void)l; return strxfrm(d, s, n); }
static int wcscoll_l_fake(const wchar_t *a, const wchar_t *b, void *l) { (void)l; return wcscoll(a, b); }
static size_t wcsxfrm_l_fake(wchar_t *d, const wchar_t *s, size_t n, void *l) { (void)l; return wcsxfrm(d, s, n); }
static size_t strftime_l_fake(char *s, size_t m, const char *f, const struct tm *t, void *l) { (void)l; return strftime(s, m, f, t); }
static double strtod_l_fake(const char *s, char **e, void *l) { (void)l; return strtod(s, e); }
static float strtof_l_fake(const char *s, char **e, void *l) { (void)l; return strtof(s, e); }
static long strtol_l_fake(const char *s, char **e, int b, void *l) { (void)l; return strtol(s, e, b); }
static unsigned long strtoul_l_fake(const char *s, char **e, int b, void *l) { (void)l; return strtoul(s, e, b); }
static long long strtoll_l_fake(const char *s, char **e, int b, void *l) { (void)l; return strtoll(s, e, b); }
static unsigned long long strtoull_l_fake(const char *s, char **e, int b, void *l) { (void)l; return strtoull(s, e, b); }
static int strcasecmp_l_fake(const char *a, const char *b, void *l) { (void)l; return strcasecmp(a, b); }
static int strncasecmp_l_fake(const char *a, const char *b, size_t n, void *l) { (void)l; return strncasecmp(a, b, n); }

// Multibyte conversion. bionic's mbstate_t is 8 bytes but Darwin's is 128, so
// Darwin's functions must never see a bionic mbstate_t. We implement UTF-8
// (what Android uses) ourselves and ignore the state for complete sequences.
static size_t utf8_decode(wchar_t *pwc, const char *s, size_t n) {
  const unsigned char *u = (const unsigned char *)s;
  if (n == 0) return (size_t)-2;
  uint32_t c = u[0];
  size_t len;
  if (c < 0x80) len = 1;
  else if ((c & 0xe0) == 0xc0) { len = 2; c &= 0x1f; }
  else if ((c & 0xf0) == 0xe0) { len = 3; c &= 0x0f; }
  else if ((c & 0xf8) == 0xf0) { len = 4; c &= 0x07; }
  else { errno = EILSEQ; return (size_t)-1; }
  if (n < len) return (size_t)-2;
  for (size_t i = 1; i < len; i++) {
    if ((u[i] & 0xc0) != 0x80) { errno = EILSEQ; return (size_t)-1; }
    c = (c << 6) | (u[i] & 0x3f);
  }
  if (pwc) *pwc = (wchar_t)c;
  return c ? len : 0;
}
static size_t utf8_encode(char *s, wchar_t wc) {
  uint32_t c = (uint32_t)wc;
  if (c < 0x80) { s[0] = (char)c; return 1; }
  if (c < 0x800) { s[0] = (char)(0xc0 | (c >> 6)); s[1] = (char)(0x80 | (c & 63)); return 2; }
  if (c < 0x10000) { s[0] = (char)(0xe0 | (c >> 12)); s[1] = (char)(0x80 | ((c >> 6) & 63)); s[2] = (char)(0x80 | (c & 63)); return 3; }
  if (c < 0x110000) { s[0] = (char)(0xf0 | (c >> 18)); s[1] = (char)(0x80 | ((c >> 12) & 63)); s[2] = (char)(0x80 | ((c >> 6) & 63)); s[3] = (char)(0x80 | (c & 63)); return 4; }
  errno = EILSEQ;
  return (size_t)-1;
}
static size_t mbrtowc_fake(wchar_t *pwc, const char *s, size_t n, void *ps) {
  (void)ps;
  if (!s) return 0;
  return utf8_decode(pwc, s, n);
}
static size_t mbrlen_fake(const char *s, size_t n, void *ps) { return mbrtowc_fake(NULL, s, n, ps); }
static int mbtowc_fake(wchar_t *pwc, const char *s, size_t n) {
  if (!s) return 0;
  size_t r = utf8_decode(pwc, s, n);
  return (r == (size_t)-1 || r == (size_t)-2) ? -1 : (int)r;
}
static int mblen_fake(const char *s, size_t n) { return mbtowc_fake(NULL, s, n); }
static size_t wcrtomb_fake(char *s, wchar_t wc, void *ps) {
  (void)ps;
  char tmp[4];
  if (!s) return 1;
  size_t r = utf8_encode(tmp, wc);
  if (r != (size_t)-1) memcpy(s, tmp, r);
  return r;
}
static int wctomb_fake(char *s, wchar_t wc) { if (!s) return 0; size_t r = wcrtomb_fake(s, wc, NULL); return r == (size_t)-1 ? -1 : (int)r; }
static int mbsinit_fake(const void *ps) { (void)ps; return 1; }
static size_t mbsnrtowcs_fake(wchar_t *dst, const char **src, size_t nms, size_t len, void *ps) {
  (void)ps;
  const char *s = *src;
  size_t out = 0, used = 0;
  while ((!dst || out < len) && used < nms) {
    wchar_t wc;
    size_t r = utf8_decode(&wc, s + used, nms - used);
    if (r == (size_t)-1) { if (dst) *src = s + used; return (size_t)-1; }
    if (r == (size_t)-2) break;
    if (r == 0) { if (dst) { dst[out] = 0; *src = NULL; } return out; }
    if (dst) dst[out] = wc;
    out++;
    used += r;
  }
  if (dst) *src = s + used;
  return out;
}
static size_t mbsrtowcs_fake(wchar_t *dst, const char **src, size_t len, void *ps) {
  return mbsnrtowcs_fake(dst, src, (size_t)-1 / 2, len, ps);
}
static size_t mbstowcs_fake(wchar_t *dst, const char *src, size_t len) { const char *s = src; return mbsrtowcs_fake(dst, &s, len, NULL); }
static size_t wcsnrtombs_fake(char *dst, const wchar_t **src, size_t nwc, size_t len, void *ps) {
  (void)ps;
  const wchar_t *s = *src;
  size_t out = 0;
  for (size_t i = 0; i < nwc; i++) {
    char tmp[4];
    if (s[i] == 0) { if (dst) { if (out < len) dst[out] = 0; *src = NULL; } return out; }
    size_t r = utf8_encode(tmp, s[i]);
    if (r == (size_t)-1) { if (dst) *src = s + i; return (size_t)-1; }
    if (dst) {
      if (out + r > len) { *src = s + i; return out; }
      memcpy(dst + out, tmp, r);
    }
    out += r;
  }
  if (dst) *src = s + nwc;
  return out;
}
static size_t wcsrtombs_fake(char *dst, const wchar_t **src, size_t len, void *ps) {
  return wcsnrtombs_fake(dst, src, (size_t)-1 / 8, len, ps);
}
static size_t wcstombs_fake(char *dst, const wchar_t *src, size_t len) { const wchar_t *s = src; return wcsrtombs_fake(dst, &s, len, NULL); }
static wint_t btowc_fake(int c) { return (c >= 0 && c < 0x80) ? (wint_t)c : WEOF; }
static int wctob_fake(wint_t c) { return (c < 0x80) ? (int)c : EOF; }

// ---------------------------------------------------------------------------
// dl*
// ---------------------------------------------------------------------------

static __thread char t_dlerror[256];
static void *dlopen_fake(const char *name, int flags) {
  (void)flags;
  if (!name) return (void *)0x1001; // the "main program"
  const char *base = strrchr(name, '/');
  base = base ? base + 1 : name;
  // Only say yes to libraries we emulate. Saying no to libaaudio.so makes the
  // engine's audio code fall back to OpenSL ES, which we do implement.
  static const char *known[] = { "libc.so", "libm.so", "libdl.so", "liblog.so", "libandroid.so",
                                 "libEGL.so", "libGLESv1_CM.so", "libGLESv2.so", "libGLESv3.so",
                                 "libOpenSLES.so", "libz.so", "libc++_shared.so", "libyoyo.so" };
  for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++)
    if (!strcmp(base, known[i])) { log_printf("dlopen(%s) -> emulated", name); return (void *)(uintptr_t)(0x1000 + 0x10 * (i + 1)); }
  log_printf("dlopen(%s) -> NULL (not emulated)", name);
  snprintf(t_dlerror, sizeof(t_dlerror), "dlopen failed: library \"%s\" not found", name);
  return NULL;
}
static void *dlsym_fake(void *handle, const char *name) {
  (void)handle;
  uintptr_t a = imports_lookup(name);
  if (!a) {
    log_printf("dlsym(%s) -> NULL", name ? name : "(null)");
    snprintf(t_dlerror, sizeof(t_dlerror), "undefined symbol: %s", name ? name : "");
  }
  return (void *)a;
}
static int dlclose_fake(void *h) { (void)h; return 0; }
static char *dlerror_fake(void) { if (!t_dlerror[0]) return NULL; static __thread char copy[256]; strcpy(copy, t_dlerror); t_dlerror[0] = 0; return copy; }
static int dladdr_fake(const void *addr, void *info) { return so_dladdr(addr, info); }

// ---------------------------------------------------------------------------
// networking: the port is offline; fail cleanly
// ---------------------------------------------------------------------------

static int net_fail(void) { errno = ENETUNREACH; return -1; }
static int getaddrinfo_fake(const char *n, const char *s, const void *h, void **res) { (void)n; (void)s; (void)h; if (res) *res = NULL; return 8; /* EAI_NONAME */ }
static void freeaddrinfo_fake(void *r) { (void)r; }
static const char *gai_strerror_fake(int e) { (void)e; return "network disabled"; }
static void *gethostbyname_fake(const char *n) { (void)n; return NULL; }

// ---------------------------------------------------------------------------
// table
// ---------------------------------------------------------------------------

#define E(name, fn) { name, (uintptr_t)&(fn) }
const DynLibFunction libc_shim_table[] = {
  E("__errno", errno_fake),
  E("__stack_chk_fail", stack_chk_fail_fake),
  E("__stack_chk_guard", stack_chk_guard_fake),
  E("__sF", fake_sF),
  E("stdin", fake_stdin), E("stdout", fake_stdout), E("stderr", fake_stderr),
  E("_ctype_", ctype_ptr),

  // stdio
  E("fopen", fopen_fake), E("fopen64", fopen_fake), E("freopen", freopen_fake), E("fdopen", fdopen),
  E("fclose", fclose_fake), E("fread", fread_fake), E("fwrite", fwrite_fake), E("fgets", fgets_fake),
  E("fputs", fputs_fake), E("fputc", fputc_fake), E("putc", fputc_fake), E("getc", getc_fake),
  E("fgetc", fgetc_fake), E("ungetc", ungetc_fake), E("fseek", fseek_fake), E("fseeko", fseeko_fake),
  E("fseeko64", fseeko_fake), E("ftell", ftell_fake), E("ftello", ftello_fake), E("ftello64", ftello_fake),
  E("rewind", rewind_fake), E("fflush", fflush_fake), E("ferror", ferror_fake), E("feof", feof_fake),
  E("clearerr", clearerr_fake), E("fileno", fileno_fake), E("setvbuf", setvbuf_fake), E("setbuf", setbuf_fake),
  E("fgetpos", fgetpos_fake), E("fsetpos", fsetpos_fake), E("getline", getline_fake), E("getdelim", getdelim_fake),
  E("puts", puts_fake), E("putchar", putchar_fake), E("perror", perror_fake), E("tmpfile", tmpfile_fake),
  E("vprintf", vprintf_fake), E("vfprintf", vfprintf_fake), E("vsnprintf", vsnprintf_fake),
  E("vsprintf", vsprintf_fake), E("vasprintf", vasprintf_fake), E("vsscanf", vsscanf_fake),
  E("vfscanf", vfscanf_fake), E("vdprintf", vdprintf_fake),
  E("__vsnprintf_chk", vsnprintf_chk_fake), E("__vsprintf_chk", vsprintf_chk_fake),
  E("printf", tramp_printf), E("fprintf", tramp_fprintf), E("sprintf", tramp_sprintf),
  E("snprintf", tramp_snprintf), E("asprintf", tramp_asprintf), E("dprintf", tramp_dprintf),
  E("swprintf", tramp_swprintf), E("sscanf", tramp_sscanf), E("fscanf", tramp_fscanf),
  E("syslog", tramp_syslog), E("__snprintf_chk", tramp_snprintf_chk), E("__sprintf_chk", tramp_sprintf_chk),

  // Android log
  E("__android_log_print", tramp_android_log_print), E("__android_log_assert", tramp_android_log_assert),
  E("__android_log_write", android_log_write_fake), E("__android_log_vprint", android_log_vprint_fake),
  E("__android_log_buf_write", android_log_buf_write_fake), E("__android_log_is_loggable", android_log_is_loggable_fake),

  // fortify
  E("__memcpy_chk", memcpy_chk), E("__memmove_chk", memmove_chk), E("__memset_chk", memset_chk),
  E("__strcat_chk", strcat_chk), E("__strncat_chk", strncat_chk), E("__strcpy_chk", strcpy_chk),
  E("__stpcpy_chk", stpcpy_chk), E("__strncpy_chk", strncpy_chk), E("__strncpy_chk2", strncpy_chk2),
  E("__strlen_chk", strlen_chk), E("__strchr_chk", strchr_chk), E("__strrchr_chk", strrchr_chk),
  E("__strlcpy_chk", strlcpy_chk), E("__strlcat_chk", strlcat_chk), E("__memchr_chk", memchr_chk),
  E("__read_chk", read_chk), E("__fgets_chk", fgets_chk), E("__fread_chk", fread_chk),
  E("__FD_SET_chk", fd_chk_noop), E("__FD_CLR_chk", fd_chk_noop), E("__FD_ISSET_chk", fd_chk_noop),

  // files
  E("open", open_fake), E("open64", open_fake), E("__open_2", open_2_fake), E("openat", openat_fake),
  E("__openat_2", openat_2_fake), E("creat", creat_fake), E("fcntl", fcntl_fake), E("ioctl", ioctl_fake),
  E("unlink", unlink_fake), E("unlinkat", unlinkat_fake), E("access", access_fake), E("faccessat", faccessat_fake),
  E("mkdir", mkdir_fake), E("mkdirat", mkdirat_fake), E("rmdir", rmdir_fake), E("remove", remove_fake),
  E("rename", rename_fake), E("renameat", renameat_fake), E("chdir", chdir_fake), E("chmod", chmod_fake),
  E("fchmodat", fchmodat_fake), E("truncate", truncate_fake), E("readlink", readlink_fake),
  E("realpath", realpath_fake), E("stat", stat_fake), E("stat64", stat_fake), E("lstat", lstat_fake),
  E("lstat64", lstat_fake), E("fstat", fstat_fake), E("fstat64", fstat_fake), E("fstatat", fstatat_fake),
  E("fstatat64", fstatat_fake), E("statvfs", statvfs_fake), E("fstatvfs", fstatvfs_fake),
  E("statfs", statfs_fake), E("fstatfs", fstatfs_fake), E("opendir", opendir_fake),
  E("readdir", readdir_fake), E("readdir64", readdir_fake), E("readdir_r", readdir_r_fake),
  E("scandir", scandir_fake), E("mmap", mmap_fake), E("mmap64", mmap_fake), E("mprotect", mprotect_fake),
  E("madvise", madvise_fake), E("posix_madvise", madvise_fake), E("utimes", utimes_fake),
  E("utimensat", utimensat_fake), E("futimens", futimens_fake),

  // time
  E("clock_gettime", clock_gettime_fake), E("clock_getres", clock_getres_fake),
  E("clock_nanosleep", clock_nanosleep_fake), E("gettimeofday", gettimeofday_fake),

  // process / system
  E("gettid", gettid_fake), E("syscall", syscall_fake), E("prctl", prctl_fake), E("getauxval", getauxval_fake),
  E("sysconf", sysconf_fake), E("__system_property_get", system_property_get_fake),
  E("__system_property_find", system_property_find_fake), E("uname", uname_fake),
  E("android_set_abort_message", android_set_abort_message_fake), E("__cxa_atexit", cxa_atexit_fake),
  E("__cxa_finalize", cxa_finalize_fake), E("atexit", atexit_fake), E("__register_atfork", register_atfork_fake),
  E("pthread_atfork", register_atfork_fake), E("__cxa_thread_atexit_impl", cxa_thread_atexit_impl_fake),
  E("exit", exit_fake), E("abort", abort_fake), E("sigaction", sigaction_fake), E("signal", signal_fake),
  E("bsd_signal", signal_fake), E("raise", raise_fake), E("kill", kill_fake), E("sigprocmask", sigprocmask_fake),
  E("pthread_sigmask", pthread_sigmask_fake), E("sigemptyset", sigemptyset_fake), E("sigfillset", sigfillset_fake),
  E("sigaddset", sigaddset_fake), E("sigdelset", sigdelset_fake), E("sigismember", sigismember_fake),
  E("sigaltstack", sigaltstack_fake), E("getrlimit", getrlimit_fake), E("setrlimit", setrlimit_fake),
  E("getrusage", getrusage_fake), E("sched_getcpu", sched_getcpu_fake), E("sched_setaffinity", sched_setaffinity_fake),
  E("sched_getaffinity", sched_getaffinity_fake), E("setpriority", setpriority_fake), E("getpriority", getpriority_fake),

  // memory
  E("memalign", memalign_fake), E("posix_memalign", posix_memalign_fake),
  E("malloc_usable_size", malloc_usable_size_fake), E("pvalloc", pvalloc_fake), E("mallinfo", mallinfo_fake),

  // long double
  E("strtold", strtold_fake), E("strtold_l", strtold_l_fake), E("wcstold", wcstold_fake),

  // locale / ctype / multibyte
  E("newlocale", newlocale_fake), E("freelocale", freelocale_fake), E("uselocale", uselocale_fake),
  E("duplocale", duplocale_fake), E("setlocale", setlocale_fake), E("__ctype_get_mb_cur_max", ctype_get_mb_cur_max_fake),
  E("isalpha_l", isalpha_l_fake), E("isdigit_l", isdigit_l_fake), E("islower_l", islower_l_fake),
  E("isupper_l", isupper_l_fake), E("isxdigit_l", isxdigit_l_fake), E("isspace_l", isspace_l_fake),
  E("isprint_l", isprint_l_fake), E("ispunct_l", ispunct_l_fake), E("iscntrl_l", iscntrl_l_fake),
  E("isalnum_l", isalnum_l_fake), E("isblank_l", isblank_l_fake), E("isgraph_l", isgraph_l_fake),
  E("toupper_l", toupper_l_fake), E("tolower_l", tolower_l_fake),
  E("iswalpha_l", iswalpha_l_fake), E("iswblank_l", iswblank_l_fake), E("iswcntrl_l", iswcntrl_l_fake),
  E("iswdigit_l", iswdigit_l_fake), E("iswlower_l", iswlower_l_fake), E("iswprint_l", iswprint_l_fake),
  E("iswpunct_l", iswpunct_l_fake), E("iswspace_l", iswspace_l_fake), E("iswupper_l", iswupper_l_fake),
  E("iswxdigit_l", iswxdigit_l_fake), E("iswalnum_l", iswalnum_l_fake), E("iswgraph_l", iswgraph_l_fake),
  E("towlower_l", towlower_l_fake), E("towupper_l", towupper_l_fake), E("strcoll_l", strcoll_l_fake),
  E("strxfrm_l", strxfrm_l_fake), E("wcscoll_l", wcscoll_l_fake), E("wcsxfrm_l", wcsxfrm_l_fake),
  E("strftime_l", strftime_l_fake), E("strtod_l", strtod_l_fake), E("strtof_l", strtof_l_fake),
  E("strtol_l", strtol_l_fake), E("strtoul_l", strtoul_l_fake), E("strtoll_l", strtoll_l_fake),
  E("strtoull_l", strtoull_l_fake), E("strcasecmp_l", strcasecmp_l_fake), E("strncasecmp_l", strncasecmp_l_fake),
  E("mbrtowc", mbrtowc_fake), E("mbrlen", mbrlen_fake), E("mbtowc", mbtowc_fake), E("mblen", mblen_fake),
  E("wcrtomb", wcrtomb_fake), E("wctomb", wctomb_fake), E("mbsinit", mbsinit_fake),
  E("mbsnrtowcs", mbsnrtowcs_fake), E("mbsrtowcs", mbsrtowcs_fake), E("mbstowcs", mbstowcs_fake),
  E("wcsnrtombs", wcsnrtombs_fake), E("wcsrtombs", wcsrtombs_fake), E("wcstombs", wcstombs_fake),
  E("btowc", btowc_fake), E("wctob", wctob_fake),

  // dl
  E("dlopen", dlopen_fake), E("dlsym", dlsym_fake), E("dlclose", dlclose_fake), E("dlerror", dlerror_fake),
  E("dladdr", dladdr_fake), E("dl_iterate_phdr", so_dl_iterate_phdr),

  // network (offline)
  E("socket", net_fail), E("connect", net_fail), E("bind", net_fail), E("listen", net_fail),
  E("accept", net_fail), E("send", net_fail), E("sendto", net_fail), E("recv", net_fail),
  E("recvfrom", net_fail), E("setsockopt", net_fail), E("getsockopt", net_fail), E("getsockname", net_fail),
  E("getpeername", net_fail), E("shutdown", net_fail), E("select", net_fail), E("poll", net_fail),
  E("getaddrinfo", getaddrinfo_fake), E("freeaddrinfo", freeaddrinfo_fake), E("gai_strerror", gai_strerror_fake),
  E("gethostbyname", gethostbyname_fake),
};
const size_t libc_shim_count = sizeof(libc_shim_table) / sizeof(libc_shim_table[0]);

void libc_shim_init(void) { ctype_init(); }
