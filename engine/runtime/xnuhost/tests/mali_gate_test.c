// SPDX-License-Identifier: MIT
// A phone-side smoke test for xs_gpu_call (stub_abi.h): map stub.bin, call the gate at
// XS_GPU_OFF, and make the kbase handshake and one SAME_VA allocation through it. It needs a
// real /dev/mali0 and a stub.bin built from this tree; it does not install a seccomp filter.
//
//   clang -O2 -Wall -Wextra mali_gate_test.c -o mali_gate_test
//   ./mali_gate_test [build/android/stub.bin]
//
// The filter's own rules are tested by test_xnuhost.c. This test is for a phone (Termux or an
// app process) where the gate's Linux calls actually reach the kernel.
#define _GNU_SOURCE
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
enum { XS_GPU_OPEN = 1, XS_GPU_IOCTL, XS_GPU_MMAP, XS_GPU_MUNMAP, XS_GPU_CLOSE };
typedef long (*gate_fn)(long, long, long, long, long, long, long);

// The few kbase UAPI values this test uses (Linux ioctl encoding, as the gate's kernel sees it).
#define KBASE_IOCTL_TYPE 0x80u
#define K_IOC(dir, type, nr, size) (((dir) << 30) | ((size) << 16) | ((type) << 8) | (nr))
#define K_IOW(type, nr, size) K_IOC(1u, type, nr, size)
#define K_IOWR(type, nr, size) K_IOC(3u, type, nr, size)
#define KBASE_IOCTL_VERSION_CHECK_CSF K_IOWR(KBASE_IOCTL_TYPE, 52, 4)
#define KBASE_IOCTL_VERSION_CHECK_JM K_IOWR(KBASE_IOCTL_TYPE, 0, 4)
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

static void *read_blob(const char *path, size_t *size)
{
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) { fprintf(stderr, "open %s: %s\n", path, strerror(errno)); return NULL; }
  struct stat st;
  if (fstat(fd, &st) < 0 || st.st_size <= 0) { fprintf(stderr, "fstat %s: %s\n", path, strerror(errno)); close(fd); return NULL; }
  *size = (size_t)st.st_size;
  void *p = mmap(NULL, (*size + 4095) & ~(size_t)4095, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) { perror("mmap"); close(fd); return NULL; }
  size_t got = 0;
  while (got < *size) {
    ssize_t n = read(fd, (char *)p + got, *size - got);
    if (n <= 0) { fprintf(stderr, "read %s: %s\n", path, n < 0 ? strerror(errno) : "short"); munmap(p, *size); close(fd); return NULL; }
    got += (size_t)n;
  }
  close(fd);
  if (mprotect(p, (*size + 4095) & ~(size_t)4095, PROT_READ | PROT_EXEC) < 0) {
    perror("mprotect"); munmap(p, *size); return NULL;
  }
  return p;
}

int main(int argc, char **argv)
{
  setbuf(stdout, NULL);
  const char *path = argc > 1 ? argv[1] : "build/android/stub.bin";
  size_t size = 0;
  void *blob = read_blob(path, &size);
  if (!blob) return 1;
  gate_fn gate = (gate_fn)((char *)blob + XS_GPU_OFF);

  long fd = gate(XS_GPU_OPEN, (long)"/dev/mali0", O_RDWR | O_CLOEXEC, 0, 0, 0, 0);
  printf("open: %ld (%s)\n", fd, fd < 0 ? strerror((int)-fd) : "ok");
  if (fd < 0) return 1;

  struct version_check ver = { 0 };
  long r = gate(XS_GPU_IOCTL, fd, KBASE_IOCTL_VERSION_CHECK_CSF, (long)&ver, 0, 0, 0);
  printf("csf version: %ld (%s) %u.%u\n", r, r < 0 ? strerror((int)-r) : "ok", ver.major, ver.minor);
  if (r < 0) {
    ver = (struct version_check){ 0 };
    r = gate(XS_GPU_IOCTL, fd, KBASE_IOCTL_VERSION_CHECK_JM, (long)&ver, 0, 0, 0);
    printf("jm version: %ld (%s) %u.%u\n", r, r < 0 ? strerror((int)-r) : "ok", ver.major, ver.minor);
  }
  if (r < 0) return 1;

  struct set_flags flags = { 0 };
  r = gate(XS_GPU_IOCTL, fd, KBASE_IOCTL_SET_FLAGS, (long)&flags, 0, 0, 0);
  printf("set flags: %ld (%s)\n", r, r < 0 ? strerror((int)-r) : "ok");
  if (r < 0) return 1;

  void *track = (void *)gate(XS_GPU_MMAP, 0, 4096, PROT_NONE, MAP_SHARED, fd, BASE_MEM_MAP_TRACKING_HANDLE);
  printf("tracking mmap: %p (%s)\n", track, (long)track < 0 ? strerror((int)-(long)track) : "ok");
  if ((long)track < 0) return 1;

  union mem_alloc a = { .in = { .va_pages = 1, .commit_pages = 1, .extension = 0,
      .flags = BASE_MEM_PROT_CPU_RD | BASE_MEM_PROT_CPU_WR | BASE_MEM_PROT_GPU_RD | BASE_MEM_PROT_GPU_WR | BASE_MEM_SAME_VA } };
  r = gate(XS_GPU_IOCTL, fd, KBASE_IOCTL_MEM_ALLOC, (long)&a, 0, 0, 0);
  printf("mem alloc: %ld (%s) flags=0x%llx gpu_va=0x%llx\n", r, r < 0 ? strerror((int)-r) : "ok",
         (unsigned long long)a.out.flags, (unsigned long long)a.out.gpu_va);
  if (r < 0) return 1;

  unsigned char *bo = (unsigned char *)gate(XS_GPU_MMAP, 0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, a.out.gpu_va);
  printf("bo mmap: %p (%s)\n", bo, (long)bo < 0 ? strerror((int)-(long)bo) : "ok");
  if ((long)bo < 0) return 1;
  memset(bo, 0x5a, 4096);
  printf("bo[0]=0x%02x bo[4095]=0x%02x\n", bo[0], bo[4095]);
  r = gate(XS_GPU_MUNMAP, (long)bo, 4096, 0, 0, 0, 0);
  printf("bo munmap: %ld (%s)\n", r, r < 0 ? strerror((int)-r) : "ok");
  r = gate(XS_GPU_MUNMAP, (long)track, 4096, 0, 0, 0, 0);
  printf("track munmap: %ld (%s)\n", r, r < 0 ? strerror((int)-r) : "ok");
  r = gate(XS_GPU_CLOSE, fd, 0, 0, 0, 0, 0);
  printf("close: %ld (%s)\n", r, r < 0 ? strerror((int)-r) : "ok");
  return 0;
}
