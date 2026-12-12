// SPDX-License-Identifier: MIT
// Thin guest-side forwarder for the GPU host-call gate. See mali_hostcall.h.
#define _GNU_SOURCE
#include "mali_hostcall.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define XS_GPU_OFF 0x100ull
#define XS_GPU_MAX 0x800ull
#define XS_CONFIG_MAGIC 0x4f4e45494f534750ull  // "ONEIOSGP"
#define XS_CONFIG_OFF 0x10000ull
#define XS_CONFIG_BASE_WORD 0
#define XS_CONFIG_MAGIC_WORD 5
#define XS_CONFIG_GATE_WORD 6

enum {
  XS_GPU_OPEN = 1, XS_GPU_IOCTL, XS_GPU_MMAP, XS_GPU_MUNMAP, XS_GPU_CLOSE,
  XS_GPU_PPOLL, XS_GPU_READ, XS_GPU_WRITE, XS_GPU_FCNTL, XS_GPU_LSEEK,
  XS_GPU_FSTAT, XS_GPU_MADVISE, XS_GPU_MPROTECT, XS_GPU_PREAD
};

typedef long (*mali_gate_fn)(long, long, long, long, long, long, long);

static mali_gate_fn g_gate;
static uintptr_t g_gate_address;
static int g_init_result = -1;
static unsigned char g_tracked[4096];

// Track GPU mappings so munmap/mprotect/madvise only go to the host for memory that really came
// from a GPU mmap. Ordinary guest mappings must stay with XNU.
#define MAX_GPU_MAPS 1024
struct gpu_map {
  uintptr_t addr;
  size_t len;
  int fd;
};
static struct gpu_map g_maps[MAX_GPU_MAPS];
static unsigned g_map_count;

static int map_add(uintptr_t addr, size_t len, int fd)
{
  if (g_map_count == MAX_GPU_MAPS) return -1;
  g_maps[g_map_count++] = (struct gpu_map){ addr, len, fd };
  return 0;
}

static int map_contains(uintptr_t addr, size_t len)
{
  for (unsigned i = 0; i < g_map_count; i++)
    if (addr >= g_maps[i].addr && addr - g_maps[i].addr <= g_maps[i].len &&
        len <= g_maps[i].len - (addr - g_maps[i].addr))
      return (int)i;
  return -1;
}

static void map_remove(unsigned i)
{
  g_maps[i] = g_maps[--g_map_count];
}

// The stub returns the raw Linux kernel value (negative errno); libc callers expect -1 plus
// errno. Convert at this boundary so kbase sees ordinary libc semantics.
static int gate_int(long r)
{
  if (r < 0) { errno = (int)-r; return -1; }
  return (int)r;
}

static ssize_t gate_ssize(long r)
{
  if (r < 0) { errno = (int)-r; return -1; }
  return (ssize_t)r;
}

static off_t gate_off(long r)
{
  if (r < 0) { errno = (int)-r; return (off_t)-1; }
  return (off_t)r;
}

static void *gate_ptr(long r)
{
  if (r < 0) { errno = (int)-r; return MAP_FAILED; }
  return (void *)r;
}

int mali_hostcall_ready(void) { return g_gate != NULL; }
uintptr_t mali_hostcall_gate(void) { return g_gate_address; }

static int parse_pointer(const char *text, uintptr_t *out)
{
  if (!text || !*text) return -1;
  char *end = NULL;
  errno = 0;
  unsigned long long value = strtoull(text, &end, 0);
  if (errno || end == text || *end || value == 0 || value >= (1ull << 56)) return -1;
  *out = (uintptr_t)value;
  return 0;
}

int mali_hostcall_init(void)
{
  if (g_init_result >= 0) return g_init_result;
  const char *text = getenv("ONEIOS_GPU_GATE");
  uintptr_t gate = 0;
  if (parse_pointer(text, &gate) < 0 || (gate & 3) != 0 || gate < XS_GPU_OFF) {
    g_init_result = -1;
    return -1;
  }

  const uintptr_t base = gate - (uintptr_t)XS_GPU_OFF;
  const volatile uint64_t *words = (const volatile uint64_t *)(base + (uintptr_t)XS_CONFIG_OFF);
  // The page is mapped read-only by the host. If an environment value is wrong the read can fault;
  // it is set by the task factory and not by guest input, so a fault here is a build/launch bug.
  if (words[XS_CONFIG_BASE_WORD] != (uint64_t)base ||
      words[XS_CONFIG_MAGIC_WORD] != XS_CONFIG_MAGIC ||
      words[XS_CONFIG_GATE_WORD] != (uint64_t)gate) {
    g_init_result = -1;
    return -1;
  }

  g_gate = (mali_gate_fn)gate;
  g_gate_address = gate;
  g_init_result = 0;
  return 0;
}

static int is_gpu_path(const char *path)
{
  return path && (!strncmp(path, "/dev/mali", 9) || !strncmp(path, "/dev/dma_heap/", 14) ||
                  !strncmp(path, "/dev/ion", 8));
}

static int is_gpu_fd(int fd)
{
  return fd >= 0 && fd < (int)sizeof g_tracked && g_tracked[fd];
}

static void track(int fd, int on)
{
  if (fd >= 0 && fd < (int)sizeof g_tracked) g_tracked[fd] = on ? 1 : 0;
}

int mali_host_open(const char *path, int flags, ...)
{
  mode_t mode = 0;
  if (flags & O_CREAT) {
    va_list ap;
    va_start(ap, flags);
    mode = (mode_t)va_arg(ap, int);
    va_end(ap);
  }
  if (!is_gpu_path(path)) return open(path, flags, mode);
  // No gate in this process means an ordinary Linux/Android kbase build. Keep the direct device
  // node working there. In the iOS guest the task factory always sets the variable; a set but
  // invalid value is a launch bug and is reported as ENODEV instead of silently bypassing the gate.
  if (!getenv("ONEIOS_GPU_GATE")) return open(path, flags, mode);
  if (mali_hostcall_init() < 0) {
    errno = ENODEV;
    return -1;
  }
  int fd = gate_int(g_gate(XS_GPU_OPEN, (long)path, flags, mode, 0, 0, 0));
  if (fd >= 0) track(fd, 1);
  return fd;
}

int mali_host_close(int fd)
{
  if (is_gpu_fd(fd) && mali_hostcall_ready()) {
    int r = gate_int(g_gate(XS_GPU_CLOSE, fd, 0, 0, 0, 0, 0));
    if (r == 0) {
      track(fd, 0);
      for (unsigned i = 0; i < g_map_count;)
        if (g_maps[i].fd == fd) map_remove(i); else i++;
    }
    return r;
  }
  return close(fd);
}

void *mali_host_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
  if (is_gpu_fd(fd) && mali_hostcall_ready()) {
    void *p = gate_ptr(g_gate(XS_GPU_MMAP, (long)addr, (long)len, prot, flags, fd, off));
    if (p != MAP_FAILED && map_add((uintptr_t)p, len, fd) < 0) {
      // The table is full; do not leave an untracked host mapping behind.
      g_gate(XS_GPU_MUNMAP, (long)p, (long)len, 0, 0, 0, 0);
      errno = ENOMEM;
      return MAP_FAILED;
    }
    return p;
  }
  return mmap(addr, len, prot, flags, fd, off);
}

int mali_host_munmap(void *addr, size_t len)
{
  if (mali_hostcall_ready()) {
    int i = map_contains((uintptr_t)addr, len);
    if (i >= 0) {
      int r = gate_int(g_gate(XS_GPU_MUNMAP, (long)addr, (long)len, 0, 0, 0, 0));
      if (r == 0 && g_maps[i].addr == (uintptr_t)addr && g_maps[i].len == len) map_remove((unsigned)i);
      return r;
    }
  }
  return munmap(addr, len);
}

int mali_host_mprotect(void *addr, size_t len, int prot)
{
  if (mali_hostcall_ready() && map_contains((uintptr_t)addr, len) >= 0)
    return gate_int(g_gate(XS_GPU_MPROTECT, (long)addr, (long)len, prot, 0, 0, 0));
  return mprotect(addr, len, prot);
}

int mali_host_madvise(void *addr, size_t len, int advice)
{
  if (mali_hostcall_ready() && map_contains((uintptr_t)addr, len) >= 0)
    return gate_int(g_gate(XS_GPU_MADVISE, (long)addr, (long)len, advice, 0, 0, 0));
  return madvise(addr, len, advice);
}

int mali_host_ioctl(int fd, unsigned long request, ...)
{
  va_list ap;
  va_start(ap, request);
  void *arg = va_arg(ap, void *);
  va_end(ap);
  if (is_gpu_fd(fd) && mali_hostcall_ready())
    return gate_int(g_gate(XS_GPU_IOCTL, fd, (long)request, (long)arg, 0, 0, 0));
  return ioctl(fd, request, arg);
}

ssize_t mali_host_read(int fd, void *buf, size_t count)
{
  if (is_gpu_fd(fd) && mali_hostcall_ready())
    return gate_ssize(g_gate(XS_GPU_READ, fd, (long)buf, (long)count, 0, 0, 0));
  return read(fd, buf, count);
}

ssize_t mali_host_write(int fd, const void *buf, size_t count)
{
  if (is_gpu_fd(fd) && mali_hostcall_ready())
    return gate_ssize(g_gate(XS_GPU_WRITE, fd, (long)buf, (long)count, 0, 0, 0));
  return write(fd, buf, count);
}

ssize_t mali_host_pread(int fd, void *buf, size_t count, off_t offset)
{
  if (is_gpu_fd(fd) && mali_hostcall_ready())
    return gate_ssize(g_gate(XS_GPU_PREAD, fd, (long)buf, (long)count, offset, 0, 0));
  return pread(fd, buf, count, offset);
}

int mali_host_fstat(int fd, struct stat *st)
{
#if defined(__APPLE__)
  // The host writes Linux's struct stat; copying it into Darwin's would corrupt the caller's
  // structure. The kbase backend does not call fstat, so refuse it until a conversion is added.
  (void)fd;
  (void)st;
  errno = ENOTSUP;
  return -1;
#else
  if (is_gpu_fd(fd) && mali_hostcall_ready())
    return gate_int(g_gate(XS_GPU_FSTAT, fd, (long)st, 0, 0, 0, 0));
  return fstat(fd, st);
#endif
}

int mali_host_fcntl(int fd, int cmd, ...)
{
  va_list ap;
  va_start(ap, cmd);
  long arg = va_arg(ap, long);
  va_end(ap);
  if (is_gpu_fd(fd) && mali_hostcall_ready()) {
    int r = gate_int(g_gate(XS_GPU_FCNTL, fd, cmd, arg, 0, 0, 0));
    // kbase is compiled with Linux's F_DUPFD_CLOEXEC (1030) through the override header; accept the
    // Darwin value too if this wrapper is linked from a caller that did not include that header.
    if (r >= 0 && (cmd == MALI_HOST_F_DUPFD || cmd == MALI_HOST_F_DUPFD_CLOEXEC || cmd == 67))
      track(r, 1);
    return r;
  }
  return fcntl(fd, cmd, arg);
}

off_t mali_host_lseek(int fd, off_t offset, int whence)
{
  if (is_gpu_fd(fd) && mali_hostcall_ready())
    return gate_off(g_gate(XS_GPU_LSEEK, fd, offset, whence, 0, 0, 0));
  return lseek(fd, offset, whence);
}

int mali_host_ppoll(struct pollfd *fds, nfds_t nfds, const struct timespec *timeout, const sigset_t *sigmask)
{
#if defined(__APPLE__)
  // Darwin's sigset_t is 32 bits; the Linux ppoll ABI reads 64. kbase passes NULL, but copy a
  // non-NULL mask into a zero-extended Linux-sized value rather than letting the host overread.
  unsigned long long linux_sigmask = 0;
  if (sigmask) {
    memcpy(&linux_sigmask, sigmask, sizeof(*sigmask));
    sigmask = (const sigset_t *)&linux_sigmask;
  }
#endif
  if (mali_hostcall_ready()) {
    for (nfds_t i = 0; i < nfds; i++)
      if (is_gpu_fd(fds[i].fd))
        return gate_int(g_gate(XS_GPU_PPOLL, (long)fds, (long)nfds, (long)timeout, (long)sigmask, 8, 0));
  }
#if defined(__APPLE__)
  int timeout_ms = -1;
  if (timeout) {
    if (timeout->tv_sec > INT32_MAX / 1000 - 1) timeout_ms = INT32_MAX;
    else timeout_ms = (int)(timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000);
  }
  // Darwin has no ppoll; kbase passes a NULL mask, so poll keeps the same timeout behaviour.
  return poll(fds, nfds, timeout_ms);
#else
  return ppoll(fds, nfds, timeout, sigmask);
#endif
}

int mali_host_dup(int fd)
{
  if (is_gpu_fd(fd) && mali_hostcall_ready()) return mali_host_fcntl(fd, F_DUPFD, 0);
  return dup(fd);
}

int mali_host_dup3(int oldfd, int newfd, int flags)
{
#if defined(__APPLE__)
  // Darwin has no dup3. dup2 cannot set CLOEXEC atomically; set it afterwards.
  int r = dup2(oldfd, newfd);
  if (r >= 0 && (flags & O_CLOEXEC)) {
    int fdflags = fcntl(newfd, F_GETFD);
    if (fdflags >= 0) fcntl(newfd, F_SETFD, fdflags | FD_CLOEXEC);
  }
#else
  int r = dup3(oldfd, newfd, flags);
#endif
  if (r >= 0 && is_gpu_fd(oldfd)) track(r, 1);
  return r;
}
