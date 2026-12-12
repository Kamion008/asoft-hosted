// SPDX-License-Identifier: MIT
// The guest side of xnuhost's GPU host-call gate. PanVK's kbase backend uses these calls in place
// of the libc calls it would make on a Linux host; the gate forwards them to the host's Linux kernel
// on the guest thread, so a /dev/mali0 fd, an ioctl buffer or a BO mapping needs no copy.
//
// The guest build must compile the kbase backend against Linux-compatible UAPI headers (open flags,
// mmap flags, fcntl commands, ioctl encoding and the fstat layout). This layer deliberately does no
// Darwin-to-Linux flag or ioctl translation: it is the same ABI the Termux gate test uses. Apple
// headers are still used for libc types, so a non-GPU call falls back to the normal libc path.
//
// Usage: include this header, then mali_hostcall_override.h, in kbase_kmod.c after its system
// headers; call mali_hostcall_init() once before device enumeration.
#ifndef MALI_HOSTCALL_H
#define MALI_HOSTCALL_H

#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

// The Linux values for the open flags the kbase code uses. The device-open hooks pass these to
// mali_host_open() explicitly; mali_hostcall_override.h also maps the few macros whose Darwin
// values differ inside kbase_kmod.c.
enum {
  MALI_HOST_O_RDONLY = 0,
  MALI_HOST_O_WRONLY = 1,
  MALI_HOST_O_RDWR = 2,
  MALI_HOST_O_CLOEXEC = 0x80000,
  MALI_HOST_F_DUPFD = 0,
  MALI_HOST_F_DUPFD_CLOEXEC = 1030,
};

#ifdef __cplusplus
extern "C" {
#endif

// Reads ONEIOS_GPU_GATE, validates xs_config at gate - XS_GPU_OFF, and remembers the gate. Returns 0
// on success, -1 when the variable is absent or the config page does not agree with it. It is
// idempotent; a second call returns the first result.
int mali_hostcall_init(void);

// Nonzero after a successful mali_hostcall_init().
int mali_hostcall_ready(void);

// The address of xs_gpu_call (0 before a successful init).
uintptr_t mali_hostcall_gate(void);

int mali_host_open(const char *path, int flags, ...);
int mali_host_close(int fd);
void *mali_host_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
int mali_host_munmap(void *addr, size_t len);
int mali_host_mprotect(void *addr, size_t len, int prot);
int mali_host_madvise(void *addr, size_t len, int advice);
int mali_host_ioctl(int fd, unsigned long request, ...);
ssize_t mali_host_read(int fd, void *buf, size_t count);
ssize_t mali_host_write(int fd, const void *buf, size_t count);
ssize_t mali_host_pread(int fd, void *buf, size_t count, off_t offset);
int mali_host_fstat(int fd, struct stat *st);
int mali_host_fcntl(int fd, int cmd, ...);
off_t mali_host_lseek(int fd, off_t offset, int whence);
int mali_host_ppoll(struct pollfd *fds, nfds_t nfds, const struct timespec *timeout, const sigset_t *sigmask);
int mali_host_dup(int fd);
int mali_host_dup3(int oldfd, int newfd, int flags);

#ifdef __cplusplus
}
#endif

#endif
