// SPDX-License-Identifier: MIT
// Route the kbase backend's libc calls through the gate. Include after the system headers (so the
// real prototypes are declared) and after mali_hostcall.h:
//
//   #include "mali_hostcall.h"
//   #include "mali_hostcall_override.h"
//
// The macros are deliberately limited to the calls kbase_kmod.c makes. Keeping close(), mmap() and
// ioctl() on a GPU fd on the guest thread is what makes the model work; non-GPU descriptors fall
// back to libc inside mali_hostcall.c.
#ifndef MALI_HOSTCALL_OVERRIDE_H
#define MALI_HOSTCALL_OVERRIDE_H

// kbase_kmod.c uses O_CLOEXEC and F_DUPFD_CLOEXEC; their Darwin values would reach the Linux host
// unchanged. Map them to the values the host decodes. The other open flags kbase uses are the same.
#if defined(__APPLE__)
#undef O_CLOEXEC
#define O_CLOEXEC 0x80000
#undef F_DUPFD_CLOEXEC
#define F_DUPFD_CLOEXEC 1030
#endif

#define open mali_host_open
#define close mali_host_close
#define mmap mali_host_mmap
#define munmap mali_host_munmap
#define mprotect mali_host_mprotect
#define madvise mali_host_madvise
#define ioctl mali_host_ioctl
#define read mali_host_read
#define write mali_host_write
#define pread mali_host_pread
#define fstat mali_host_fstat
#define fcntl mali_host_fcntl
#define lseek mali_host_lseek
#define ppoll mali_host_ppoll
#define dup mali_host_dup
#define dup3 mali_host_dup3

#endif
