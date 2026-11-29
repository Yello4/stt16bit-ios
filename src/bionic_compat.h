/* bionic_compat.h -- number translation between Android (bionic/Linux) and
 * the host (Darwin on iOS): errno values, open/fcntl/mmap flags, clock ids.
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 */
#ifndef STT_BIONIC_COMPAT_H
#define STT_BIONIC_COMPAT_H

// Darwin errno value -> Linux/bionic errno value (explicit tables, so this is
// testable on any host). Unknown values pass through.
int bc_errno_darwin_to_linux(int e);
// host errno -> bionic errno (identity on Linux hosts)
int bc_errno_host_to_bionic(int e);

// Linux O_* flags -> host O_* flags, and back (for F_GETFL)
int bc_open_flags_to_host(int linux_flags);
int bc_open_flags_to_linux(int host_flags);

// Linux fcntl command -> host command (-1 if unknown)
int bc_fcntl_cmd_to_host(int linux_cmd);

// Linux mmap flags -> host flags (-1 if unsupported); prot values match
int bc_mmap_flags_to_host(int linux_flags);

// Linux clockid -> host clockid
int bc_clock_to_host(int linux_clock);

// Linux signal number -> host signal number (0 if none)
int bc_signal_to_host(int linux_sig);

#endif
