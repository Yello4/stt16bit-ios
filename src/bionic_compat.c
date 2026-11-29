/* bionic_compat.c -- number translation between Android (bionic/Linux) and
 * the host (Darwin on iOS).
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 *
 * Linux values come from the Linux UAPI headers (asm-generic, as used by
 * arm64); Darwin values from the iOS SDK (<sys/errno.h>, <sys/fcntl.h>,
 * <sys/mman.h>, <time.h>).
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>

#include "bionic_compat.h"

// --- errno -------------------------------------------------------------------
// Values 1..34 are the same on both (EPERM..ERANGE), except Darwin 11 is
// EDEADLK where Linux 11 is EAGAIN. Everything from 35 up differs.
static const struct { short darwin, linux_; } errno_map[] = {
  { 11, 35 },   // EDEADLK
  { 35, 11 },   // EAGAIN / EWOULDBLOCK
  { 36, 115 },  // EINPROGRESS
  { 37, 114 },  // EALREADY
  { 38, 88 },   // ENOTSOCK
  { 39, 89 },   // EDESTADDRREQ
  { 40, 90 },   // EMSGSIZE
  { 41, 91 },   // EPROTOTYPE
  { 42, 92 },   // ENOPROTOOPT
  { 43, 93 },   // EPROTONOSUPPORT
  { 44, 94 },   // ESOCKTNOSUPPORT
  { 45, 95 },   // ENOTSUP / EOPNOTSUPP
  { 46, 96 },   // EPFNOSUPPORT
  { 47, 97 },   // EAFNOSUPPORT
  { 48, 98 },   // EADDRINUSE
  { 49, 99 },   // EADDRNOTAVAIL
  { 50, 100 },  // ENETDOWN
  { 51, 101 },  // ENETUNREACH
  { 52, 102 },  // ENETRESET
  { 53, 103 },  // ECONNABORTED
  { 54, 104 },  // ECONNRESET
  { 55, 105 },  // ENOBUFS
  { 56, 106 },  // EISCONN
  { 57, 107 },  // ENOTCONN
  { 58, 108 },  // ESHUTDOWN
  { 59, 109 },  // ETOOMANYREFS
  { 60, 110 },  // ETIMEDOUT
  { 61, 111 },  // ECONNREFUSED
  { 62, 40 },   // ELOOP
  { 63, 36 },   // ENAMETOOLONG
  { 64, 112 },  // EHOSTDOWN
  { 65, 113 },  // EHOSTUNREACH
  { 66, 39 },   // ENOTEMPTY
  { 68, 87 },   // EUSERS
  { 69, 122 },  // EDQUOT
  { 70, 116 },  // ESTALE
  { 71, 66 },   // EREMOTE
  { 77, 37 },   // ENOLCK
  { 78, 38 },   // ENOSYS
  { 79, 95 },   // EFTYPE -> EOPNOTSUPP (closest)
  { 84, 75 },   // EOVERFLOW
  { 89, 125 },  // ECANCELED
  { 90, 43 },   // EIDRM
  { 91, 42 },   // ENOMSG
  { 92, 84 },   // EILSEQ
  { 94, 74 },   // EBADMSG
  { 95, 72 },   // EMULTIHOP
  { 96, 61 },   // ENODATA
  { 97, 67 },   // ENOLINK
  { 98, 63 },   // ENOSR
  { 99, 60 },   // ENOSTR
  { 100, 71 },  // EPROTO
  { 101, 62 },  // ETIME
  { 102, 95 },  // EOPNOTSUPP
  { 104, 131 }, // ENOTRECOVERABLE
  { 105, 130 }, // EOWNERDEAD
};

int bc_errno_darwin_to_linux(int e) {
  for (unsigned i = 0; i < sizeof(errno_map) / sizeof(errno_map[0]); i++)
    if (errno_map[i].darwin == e) return errno_map[i].linux_;
  return e;
}

int bc_errno_host_to_bionic(int e) {
#ifdef __APPLE__
  return bc_errno_darwin_to_linux(e);
#else
  return e;
#endif
}

// --- open flags --------------------------------------------------------------
#define L_O_ACCMODE   03
#define L_O_CREAT     0100
#define L_O_EXCL      0200
#define L_O_NOCTTY    0400
#define L_O_TRUNC     01000
#define L_O_APPEND    02000
#define L_O_NONBLOCK  04000
#define L_O_DSYNC     010000
#define L_O_DIRECTORY 040000   /* arm64 (asm-generic arm64 overrides: 040000) */
#define L_O_NOFOLLOW  0100000  /* arm64 */
#define L_O_CLOEXEC   02000000
#define L_O_SYNC      04010000

static const struct { int l, h; } oflag_map[] = {
  { L_O_CREAT, O_CREAT }, { L_O_EXCL, O_EXCL }, { L_O_NOCTTY, O_NOCTTY },
  { L_O_TRUNC, O_TRUNC }, { L_O_APPEND, O_APPEND }, { L_O_NONBLOCK, O_NONBLOCK },
  { L_O_DIRECTORY, O_DIRECTORY }, { L_O_NOFOLLOW, O_NOFOLLOW }, { L_O_CLOEXEC, O_CLOEXEC },
};

int bc_open_flags_to_host(int lf) {
  int h = lf & L_O_ACCMODE; // O_RDONLY/O_WRONLY/O_RDWR are 0/1/2 on both
  for (unsigned i = 0; i < sizeof(oflag_map) / sizeof(oflag_map[0]); i++)
    if (lf & oflag_map[i].l) h |= oflag_map[i].h;
  if ((lf & L_O_SYNC) == L_O_SYNC) h |= O_SYNC;
  return h;
}

int bc_open_flags_to_linux(int hf) {
  int l = hf & 3;
  for (unsigned i = 0; i < sizeof(oflag_map) / sizeof(oflag_map[0]); i++)
    if (hf & oflag_map[i].h) l |= oflag_map[i].l;
  return l;
}

// --- fcntl ------------------------------------------------------------------
int bc_fcntl_cmd_to_host(int c) {
  switch (c) {
    case 0: return F_DUPFD;
    case 1: return F_GETFD;
    case 2: return F_SETFD;
    case 3: return F_GETFL;
    case 4: return F_SETFL;
    case 5: return F_GETLK;
    case 6: return F_SETLK;
    case 7: return F_SETLKW;
    case 1030: return F_DUPFD_CLOEXEC;
    default: return -1;
  }
}

// --- mmap -------------------------------------------------------------------
#define L_MAP_SHARED    0x01
#define L_MAP_PRIVATE   0x02
#define L_MAP_FIXED     0x10
#define L_MAP_ANONYMOUS 0x20
#define L_MAP_NORESERVE 0x4000

int bc_mmap_flags_to_host(int lf) {
  int h = 0;
  if (lf & L_MAP_SHARED) h |= MAP_SHARED;
  if (lf & L_MAP_PRIVATE) h |= MAP_PRIVATE;
  if (lf & L_MAP_FIXED) h |= MAP_FIXED;
  if (lf & L_MAP_ANONYMOUS) h |= MAP_ANON;
#ifdef MAP_NORESERVE
  if (lf & L_MAP_NORESERVE) h |= MAP_NORESERVE;
#endif
  return h;
}

// --- clocks -----------------------------------------------------------------
int bc_clock_to_host(int c) {
  switch (c) {
    case 0: return CLOCK_REALTIME;
    case 1: return CLOCK_MONOTONIC;
    case 2: return CLOCK_PROCESS_CPUTIME_ID;
    case 3: return CLOCK_THREAD_CPUTIME_ID;
    case 4: return CLOCK_MONOTONIC_RAW;
    case 5: return CLOCK_REALTIME;   // REALTIME_COARSE
    case 6: return CLOCK_MONOTONIC;  // MONOTONIC_COARSE
    case 7: return CLOCK_MONOTONIC;  // BOOTTIME (iOS: MONOTONIC counts sleep too)
    default: return CLOCK_MONOTONIC;
  }
}

// --- signals ----------------------------------------------------------------
int bc_signal_to_host(int s) {
  switch (s) {
    case 1: return SIGHUP; case 2: return SIGINT; case 3: return SIGQUIT; case 4: return SIGILL;
    case 5: return SIGTRAP; case 6: return SIGABRT; case 7: return SIGBUS; case 8: return SIGFPE;
    case 9: return SIGKILL; case 10: return SIGUSR1; case 11: return SIGSEGV; case 12: return SIGUSR2;
    case 13: return SIGPIPE; case 14: return SIGALRM; case 15: return SIGTERM; case 17: return SIGCHLD;
    case 18: return SIGCONT; case 19: return SIGSTOP; case 20: return SIGTSTP;
    default: return 0;
  }
}
