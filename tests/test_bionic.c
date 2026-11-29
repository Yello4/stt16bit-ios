/* test_bionic.c -- checks src/bionic_compat.c. Copyright (c) 2026 Yello4. MIT. */
#include <stdio.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/mman.h>
#include "../src/bionic_compat.h"
static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
int main(void) {
  // Darwin -> Linux errno numbers (literal values; host independent)
  CHECK(bc_errno_darwin_to_linux(35) == 11);   // EAGAIN
  CHECK(bc_errno_darwin_to_linux(60) == 110);  // ETIMEDOUT
  CHECK(bc_errno_darwin_to_linux(78) == 38);   // ENOSYS
  CHECK(bc_errno_darwin_to_linux(2) == 2);     // ENOENT unchanged
  CHECK(bc_errno_darwin_to_linux(11) == 35);   // EDEADLK
  CHECK(bc_errno_darwin_to_linux(45) == 95);   // ENOTSUP
  CHECK(bc_errno_darwin_to_linux(36) == 115);  // EINPROGRESS
  // Linux flag values -> host constants (on a Linux host the result must be
  // the host's own constant, which proves the Linux-side numbers are right)
  CHECK(bc_open_flags_to_host(0100 | 01000 | 1) == (O_CREAT | O_TRUNC | O_WRONLY));
  CHECK(bc_open_flags_to_host(02000 | 04000 | 2) == (O_APPEND | O_NONBLOCK | O_RDWR));
  CHECK(bc_open_flags_to_host(0200) == O_EXCL);
  CHECK(bc_open_flags_to_host(02000000) == O_CLOEXEC);
  CHECK(bc_open_flags_to_host(040000) == O_DIRECTORY);
  CHECK(bc_open_flags_to_linux(O_NONBLOCK | O_RDWR) == (04000 | 2));
  CHECK(bc_mmap_flags_to_host(0x22) == (MAP_PRIVATE | MAP_ANONYMOUS));
  CHECK(bc_mmap_flags_to_host(0x12) == (MAP_PRIVATE | MAP_FIXED));
  CHECK(bc_clock_to_host(0) == CLOCK_REALTIME);
  CHECK(bc_clock_to_host(1) == CLOCK_MONOTONIC);
  CHECK(bc_fcntl_cmd_to_host(4) == F_SETFL);
  CHECK(bc_fcntl_cmd_to_host(6) == F_SETLK);
  printf("test_bionic: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
