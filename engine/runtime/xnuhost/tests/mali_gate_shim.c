// SPDX-License-Identifier: MIT
// A temporary LD_PRELOAD harness for the gate: it sends the Linux PanVK kbase library's calls on
// /dev/mali0 through xs_gpu_call, so a phone can prove the gate's syscall model without building the
// Mach-O guest stack. This is not app code and it is not a Darwin/Linux translation layer: it runs
// against an Android/Linux libc, where open/mmap/ioctl/fstat already use Linux's ABI.
//
//   XS_STUB_BIN=$PWD/build/android/stub.bin \
//   LD_PRELOAD=$PWD/libmaligate.so ./panvk_probe ./libvulkan_panfrost-android-aarch64.so
//
// The guest version has to translate Darwin's flags, ioctl encoding and struct stat; see
// docs/mali-guest-panvk.md in the app repository.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#define XS_GPU_OFF 0x100ull
enum {
  XS_GPU_OPEN = 1, XS_GPU_IOCTL, XS_GPU_MMAP, XS_GPU_MUNMAP, XS_GPU_CLOSE,
  XS_GPU_PPOLL, XS_GPU_READ, XS_GPU_WRITE, XS_GPU_FCNTL, XS_GPU_LSEEK,
  XS_GPU_FSTAT, XS_GPU_MADVISE, XS_GPU_MPROTECT, XS_GPU_PREAD
};
typedef long (*gate_fn)(long, long, long, long, long, long, long);

static gate_fn gate;
static unsigned char tracked[4096];

static void gate_init(void)
{
  if (gate) return;
  const char *path = getenv("XS_STUB_BIN");
  if (!path || !*path) path = "build/android/stub.bin";
  int fd = (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC, 0);
  if (fd < 0) { fprintf(stderr, "mali-gate: open %s: %s\n", path, strerror(errno)); _exit(120); }
  struct stat st;
  if (syscall(SYS_fstat, fd, &st) < 0 || st.st_size <= 0) {
    fprintf(stderr, "mali-gate: fstat %s: %s\n", path, strerror(errno)); _exit(121);
  }
  size_t n = (size_t)st.st_size, len = (n + 4095) & ~(size_t)4095;
  long p = syscall(SYS_mmap, 0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p < 0) { fprintf(stderr, "mali-gate: mmap: %s\n", strerror(errno)); _exit(122); }
  size_t got = 0;
  while (got < n) {
    long r = syscall(SYS_read, fd, (char *)p + got, n - got);
    if (r <= 0) { fprintf(stderr, "mali-gate: read: %s\n", r < 0 ? strerror(errno) : "short"); _exit(123); }
    got += (size_t)r;
  }
  syscall(SYS_close, fd);
  if (syscall(SYS_mprotect, p, len, PROT_READ | PROT_EXEC) < 0) {
    fprintf(stderr, "mali-gate: mprotect: %s\n", strerror(errno)); _exit(124);
  }
  gate = (gate_fn)((char *)p + XS_GPU_OFF);
}

static int is_gpu_path(const char *p)
{
  return p && (!strncmp(p, "/dev/mali", 9) || !strncmp(p, "/dev/dma_heap/", 14) || !strncmp(p, "/dev/ion", 8));
}
static int is_gpu_fd(int fd) { return fd >= 0 && fd < (int)sizeof tracked && tracked[fd]; }
static void track(int fd, int on) { if (fd >= 0 && fd < (int)sizeof tracked) tracked[fd] = on ? 1 : 0; }

static int raw_openat(int dirfd, const char *path, int flags, mode_t mode)
{
  return (int)syscall(SYS_openat, dirfd, path, flags, mode);
}

static int open_common(int dirfd, const char *path, int flags, mode_t mode)
{
  gate_init();
  if (is_gpu_path(path) && (path[0] == '/' || dirfd == AT_FDCWD)) {
    int fd = (int)gate(XS_GPU_OPEN, (long)path, flags, mode, 0, 0, 0);
    if (fd >= 0) track(fd, 1);
    return fd;
  }
  return raw_openat(dirfd, path, flags, mode);
}

int open(const char *path, int flags, ...)
{
  mode_t mode = 0;
  if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = (mode_t)va_arg(ap, int); va_end(ap); }
  return open_common(AT_FDCWD, path, flags, mode);
}
int open64(const char *path, int flags, ...)
{
  mode_t mode = 0;
  if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = (mode_t)va_arg(ap, int); va_end(ap); }
  return open_common(AT_FDCWD, path, flags, mode);
}
int openat(int dirfd, const char *path, int flags, ...)
{
  mode_t mode = 0;
  if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = (mode_t)va_arg(ap, int); va_end(ap); }
  return open_common(dirfd, path, flags, mode);
}
int openat64(int dirfd, const char *path, int flags, ...)
{
  mode_t mode = 0;
  if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = (mode_t)va_arg(ap, int); va_end(ap); }
  return open_common(dirfd, path, flags, mode);
}

int close(int fd)
{
  gate_init();
  if (is_gpu_fd(fd)) {
    int r = (int)gate(XS_GPU_CLOSE, fd, 0, 0, 0, 0, 0);
    if (r == 0) track(fd, 0);
    return r;
  }
  return (int)syscall(SYS_close, fd);
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
  gate_init();
  if (is_gpu_fd(fd)) return (void *)gate(XS_GPU_MMAP, (long)addr, (long)len, prot, flags, fd, off);
  return (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
}
void *mmap64(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
  return mmap(addr, len, prot, flags, fd, off);
}

int munmap(void *addr, size_t len) { gate_init(); return (int)gate(XS_GPU_MUNMAP, (long)addr, (long)len, 0, 0, 0, 0); }
int mprotect(void *addr, size_t len, int prot) { gate_init(); return (int)gate(XS_GPU_MPROTECT, (long)addr, (long)len, prot, 0, 0, 0); }
int madvise(void *addr, size_t len, int advice) { gate_init(); return (int)gate(XS_GPU_MADVISE, (long)addr, (long)len, advice, 0, 0, 0); }

int ioctl(int fd, int req, ...)
{
  va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
  gate_init();
  if (is_gpu_fd(fd)) return (int)gate(XS_GPU_IOCTL, fd, (unsigned int)req, (long)arg, 0, 0, 0);
  return (int)syscall(SYS_ioctl, fd, req, arg);
}

ssize_t read(int fd, void *buf, size_t n)
{
  gate_init();
  if (is_gpu_fd(fd)) return (ssize_t)gate(XS_GPU_READ, fd, (long)buf, (long)n, 0, 0, 0);
  return (ssize_t)syscall(SYS_read, fd, buf, n);
}
ssize_t write(int fd, const void *buf, size_t n)
{
  gate_init();
  if (is_gpu_fd(fd)) return (ssize_t)gate(XS_GPU_WRITE, fd, (long)buf, (long)n, 0, 0, 0);
  return (ssize_t)syscall(SYS_write, fd, buf, n);
}
ssize_t pread(int fd, void *buf, size_t n, off_t off)
{
  gate_init();
  if (is_gpu_fd(fd)) return (ssize_t)gate(XS_GPU_PREAD, fd, (long)buf, (long)n, off, 0, 0);
  return (ssize_t)syscall(SYS_pread64, fd, buf, n, off);
}
ssize_t pread64(int fd, void *buf, size_t n, off_t off) { return pread(fd, buf, n, off); }

int fstat(int fd, struct stat *st)
{
  gate_init();
  if (is_gpu_fd(fd)) return (int)gate(XS_GPU_FSTAT, fd, (long)st, 0, 0, 0, 0);
  return (int)syscall(SYS_fstat, fd, st);
}

int fcntl(int fd, int cmd, ...)
{
  va_list ap; va_start(ap, cmd); long arg = va_arg(ap, long); va_end(ap);
  gate_init();
  if (is_gpu_fd(fd)) {
    int r = (int)gate(XS_GPU_FCNTL, fd, cmd, arg, 0, 0, 0);
    if (r >= 0 && (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC)) track(r, 1);
    return r;
  }
  return (int)syscall(SYS_fcntl, fd, cmd, arg);
}

off_t lseek(int fd, off_t off, int whence)
{
  gate_init();
  if (is_gpu_fd(fd)) return (off_t)gate(XS_GPU_LSEEK, fd, off, whence, 0, 0, 0);
  return (off_t)syscall(SYS_lseek, fd, off, whence);
}

int ppoll(struct pollfd *fds, nfds_t n, const struct timespec *to, const sigset_t *mask)
{
  gate_init();
  for (nfds_t i = 0; i < n; i++) if (is_gpu_fd(fds[i].fd))
    return (int)gate(XS_GPU_PPOLL, (long)fds, (long)n, (long)to, (long)mask, 8, 0);
  return (int)syscall(SYS_ppoll, fds, n, to, mask, 8);
}

int dup(int oldfd)
{
  int n = (int)syscall(SYS_dup, oldfd);
  if (is_gpu_fd(oldfd)) track(n, 1);
  return n;
}
int dup3(int oldfd, int newfd, int flags)
{
  int n = (int)syscall(SYS_dup3, oldfd, newfd, flags);
  if (is_gpu_fd(oldfd)) track(n, 1);
  return n;
}
