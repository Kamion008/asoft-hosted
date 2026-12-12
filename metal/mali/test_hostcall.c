// SPDX-License-Identifier: MIT
// Phone-side test for mali_hostcall.c: map stub.bin at an arbitrary base, synthesize the xs_config
// page the task factory would write, set ONEIOS_GPU_GATE, and run the kbase handshake through the
// wrapper. This proves the environment discovery and the forwarding; it does not install seccomp.
#define _GNU_SOURCE
#include "mali_hostcall.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define XS_GPU_OFF 0x100ull
#define XS_CONFIG_OFF 0x10000ull
#define XS_CONFIG_MAGIC 0x4f4e45494f534750ull

#define KBASE_IOCTL_TYPE 0x80u
#define K_IOC(dir, type, nr, size) (((dir) << 30) | ((size) << 16) | ((type) << 8) | (nr))
#define K_IOW(type, nr, size) K_IOC(1u, type, nr, size)
#define K_IOWR(type, nr, size) K_IOC(3u, type, nr, size)
#define KBASE_IOCTL_VERSION_CHECK_CSF K_IOWR(KBASE_IOCTL_TYPE, 52, 4)
#define KBASE_IOCTL_SET_FLAGS K_IOW(KBASE_IOCTL_TYPE, 1, 4)
#define KBASE_IOCTL_MEM_ALLOC K_IOWR(KBASE_IOCTL_TYPE, 5, 32)
#define BASE_MEM_PROT_CPU_RD (1ull << 0)
#define BASE_MEM_PROT_CPU_WR (1ull << 1)
#define BASE_MEM_PROT_GPU_RD (1ull << 2)
#define BASE_MEM_PROT_GPU_WR (1ull << 3)
#define BASE_MEM_SAME_VA (1ull << 13)
#define BASE_MEM_MAP_TRACKING_HANDLE (3ull << 12)

struct version_check { uint16_t major, minor; };
struct set_flags { uint32_t create_flags; };
union mem_alloc {
  struct { uint64_t va_pages, commit_pages, extension, flags; } in;
  struct { uint64_t flags, gpu_va; } out;
};

static int read_file(const char *path, void *dst, size_t capacity)
{
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  size_t got = 0;
  for (;;) {
    ssize_t n = read(fd, (char *)dst + got, capacity - got);
    if (n < 0) { close(fd); return -1; }
    if (n == 0) break;
    got += (size_t)n;
    if (got == capacity) break;
  }
  close(fd);
  return (int)got;
}

int main(int argc, char **argv)
{
  setbuf(stdout, NULL);
  const char *path = argc > 1 ? argv[1] : getenv("XS_STUB_BIN");
  if (!path || !*path) path = "build/android/stub.bin";

  const size_t stub_max = 0x10000;
  const size_t region = 0x11000;
  unsigned char *region_mem = mmap(NULL, region, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (region_mem == MAP_FAILED) { perror("mmap region"); return 1; }
  int stub_size = read_file(path, region_mem, stub_max);
  if (stub_size <= 0) { fprintf(stderr, "read %s: %s\n", path, strerror(errno)); return 1; }
  if (mprotect(region_mem, (size_t)((stub_size + 4095) & ~4095), PROT_READ | PROT_EXEC) < 0) {
    perror("mprotect stub");
    return 1;
  }

  const uintptr_t base = (uintptr_t)region_mem;
  volatile uint64_t *config = (volatile uint64_t *)(base + XS_CONFIG_OFF);
  config[0] = (uint64_t)base;
  config[5] = XS_CONFIG_MAGIC;
  config[6] = (uint64_t)(base + XS_GPU_OFF);

  char gate_text[32];
  snprintf(gate_text, sizeof gate_text, "0x%llx", (unsigned long long)(base + XS_GPU_OFF));
  if (setenv("ONEIOS_GPU_GATE", gate_text, 1) < 0) { perror("setenv"); return 1; }
  if (mali_hostcall_init() < 0) {
    fprintf(stderr, "mali_hostcall_init failed for %s\n", gate_text);
    return 1;
  }
  printf("gate: 0x%llx (validated)\n", (unsigned long long)mali_hostcall_gate());

  int fd = mali_host_open("/dev/mali0", O_RDWR | O_CLOEXEC, 0);
  printf("open: %d (%s)\n", fd, fd < 0 ? strerror(errno) : "ok");
  if (fd < 0) return 1;

  struct version_check ver = { 0 };
  int r = mali_host_ioctl(fd, KBASE_IOCTL_VERSION_CHECK_CSF, &ver);
  printf("csf version: %d (%s) %u.%u\n", r, r < 0 ? strerror(errno) : "ok", ver.major, ver.minor);
  if (r < 0) return 1;

  struct set_flags flags = { 0 };
  r = mali_host_ioctl(fd, KBASE_IOCTL_SET_FLAGS, &flags);
  printf("set flags: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
  if (r < 0) return 1;

  void *track = mali_host_mmap(NULL, 4096, PROT_NONE, MAP_SHARED, fd, BASE_MEM_MAP_TRACKING_HANDLE);
  printf("tracking mmap: %p (%s)\n", track, (long)track < 0 ? strerror(errno) : "ok");
  if ((long)track < 0) return 1;

  union mem_alloc a = { .in = { .va_pages = 1, .commit_pages = 1, .extension = 0,
      .flags = BASE_MEM_PROT_CPU_RD | BASE_MEM_PROT_CPU_WR | BASE_MEM_PROT_GPU_RD | BASE_MEM_PROT_GPU_WR | BASE_MEM_SAME_VA } };
  r = mali_host_ioctl(fd, KBASE_IOCTL_MEM_ALLOC, &a);
  printf("mem alloc: %d (%s) flags=0x%llx gpu_va=0x%llx\n", r, r < 0 ? strerror(errno) : "ok",
         (unsigned long long)a.out.flags, (unsigned long long)a.out.gpu_va);
  if (r < 0) return 1;

  unsigned char *bo = mali_host_mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)a.out.gpu_va);
  printf("bo mmap: %p (%s)\n", bo, (long)bo < 0 ? strerror(errno) : "ok");
  if ((long)bo < 0) return 1;
  memset(bo, 0x6b, 4096);
  printf("bo[0]=0x%02x bo[4095]=0x%02x\n", bo[0], bo[4095]);

  r = mali_host_munmap(bo, 4096);
  printf("bo munmap: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
  r = mali_host_munmap(track, 4096);
  printf("track munmap: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
  int bad = mali_host_open("/dev/mali_nonexistent", O_RDWR | O_CLOEXEC, 0);
  printf("bad open: %d (%s)\n", bad, bad < 0 ? strerror(errno) : "unexpected success");
  if (bad >= 0 || errno != ENOENT) return 1;
  r = mali_host_close(fd);
  printf("close: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
  return 0;
}
