# Mali guest host calls

This directory is the guest-side seam between PanVK's kbase backend and `xs_gpu_call`
(`engine/runtime/xnuhost/stub/stub.c`). It is **not** a native Mali kernel driver and it does not
make iOS render on Mali by itself.

## What it does

`mali_hostcall_init()` reads `ONEIOS_GPU_GATE` (set by `xh_tasks_init` in the engine), subtracts
`XS_GPU_OFF`, and validates the `xs_config` page at `base + XS_CONFIG_OFF`:

- `config->base == base`;
- `config->magic == XS_CONFIG_MAGIC` (`"ONEIOSGP"`);
- `config->gpu_call == gate`.

Then the `mali_host_*` functions forward the kbase handshake and memory calls to the gate:

| kbase call | gate operation |
| --- | --- |
| `open("/dev/mali0")`, `open("/dev/dma_heap/...")` | `XS_GPU_OPEN` |
| `ioctl` | `XS_GPU_IOCTL` |
| `mmap` / `munmap` / `mprotect` / `madvise` | the matching gate operation |
| `close`, `read`, `write`, `pread`, `fcntl`, `lseek`, `fstat`, `ppoll` | the matching gate operation |

Only descriptors opened through `mali_host_open()` are routed through the gate. GPU mappings are
tracked, so `munmap`, `mprotect` and `madvise` go to the host only for memory that came from a GPU
mmap; other memory calls fall back to libc, which is handled by XNU as before. The stub returns raw
Linux kernel values (negative errno), and the wrapper converts them at the boundary to libc's
`-1` plus `errno`. If `ONEIOS_GPU_GATE` is unset, GPU paths use the normal `/dev/mali*` open (an
ordinary Linux/Android build); if it is set but invalid, the open fails with `ENODEV` instead of
bypassing the gate.

## ABI rule

Compile the kbase backend against **Linux-compatible UAPI headers** for open flags, mmap flags,
fcntl commands, ioctl encoding and `struct stat`. This layer deliberately does no Darwin-to-Linux
translation; it forwards the same Linux ABI the Android/Termux probe uses. If a call is compiled
with Apple's flag values instead, the host kernel will see different flags and the operation will
fail or act on the wrong object.

`mali_hostcall_override.h` remaps the two differing macros kbase uses (`O_CLOEXEC` and
`F_DUPFD_CLOEXEC`) to Linux values; `mali_hostcall.h` also names `MALI_HOST_O_*` for the device-open
hooks in `panvk_device.c` and `panvk_physical_device.c`. There is no runtime translation of open or
fcntl flags.

`linux-compat/` supplies the small pieces the kbase headers need on Apple's SDK:
`<linux/ioctl.h>`, `<asm-generic/ioctl.h>`, `<linux/types.h>` and `<linux/dma-heap.h>`. Its ioctl
encoding produces the same numbers as the phone probe (`VERSION_CHECK_CSF` `0xc0048034`,
`SET_FLAGS` `0x40048001`, `MEM_ALLOC` `0xc0208005`). Put it before the SDK headers in the guest
include path.

`mali_host_fstat()` is only correct when the caller's `struct stat` is Linux's. In a Darwin build it
returns `ENOTSUP` instead of letting the host write a Linux structure into a Darwin one; the current
kbase backend does not call `fstat`. Add a field-by-field conversion before using it.

## Integration points

`kbase_kmod-hostcall.patch` is the include/init half of the hook against the `panvk-kbase`
`kbase_kmod.c`. It is intentionally tiny because the other half is in the device discovery code
that this repository does not carry.

1. Add this directory to the guest library's include path.
2. In `kbase_kmod.c`, include the two headers after its system headers and call
   `mali_hostcall_init()` before the first use:
   ```c
   #include "mali_hostcall.h"
   #include "mali_hostcall_override.h"
   ```
   `kbase_kmod-hostcall.patch` does this. If init fails, report that the GPU path is unavailable
   rather than falling back to a host renderer.
3. Apply `panvk-kbase-device-open.patch` and `kbase_kmod-hostcall.patch` after the panel's full
   profile series (`scripts/apply-patches.sh --profile g615-v11-csf`); both are refreshed against
   that tree and apply with no offsets. The first changes both kbase device opens to
   `mali_host_open()` (the `kbase-common/004` physical-device open and the `kbase-common/006` fresh
   logical-device open in `panvk_vX_device.c`) and includes `mali_hostcall.h`. The second adds the
   include/init and override header to `kbase_kmod.c`, covering the dma-heap open. Without them the
   fd is not tracked and every ioctl falls back to XNU instead of the gate.
4. Keep the `mmap` of the kbase tracking page and every SAME_VA/EXEC_VA BO on the same thread and
   through the wrapper. The gate intentionally does not copy ioctl buffers or BOs.
5. Do not route `drmPrimeFDToHandle()`, dma-buf import, external-memory-host or WSI through this
   layer yet: `panvk-kbase` returns `NULL` for BO import, and the gate has no dma-buf handle/export
   model. Copy IOSurfaces into guest memory first.

## Test on a phone

```sh
clang -O2 -Wall -Wextra -Werror -I. mali_hostcall.c test_hostcall.c -o mali_hostcall_test
XS_STUB_BIN=$PWD/../../engine/runtime/xnuhost/build/android/stub.bin ./mali_hostcall_test
```

The test maps `stub.bin` at an arbitrary address, synthesizes the config page, sets
`ONEIOS_GPU_GATE`, runs the CSF version check, `SET_FLAGS`, the tracking mmap, one SAME_VA
`MEM_ALLOC`, a BO mmap with a write/read, and the teardown. It does **not** install seccomp; the
real-filter test is `engine/runtime/xnuhost/tests/test_xnuhost.c` (`XH_GATE_SECCOMP=1`).

`test_panvk_gate.c` goes one level up when a full PanVK kbase library has been built: it creates a
logical device, allocates a 4 KiB buffer, records `vkCmdFillBuffer(0x12345678)`, submits it with a
fence, and checks the mapped result.

```sh
clang -O2 -Wall -Wextra -Werror test_panvk_gate.c -o test_panvk_gate -ldl
XS_STUB_BIN=../../engine/runtime/xnuhost/build/android/stub.bin \
PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 \
./test_panvk_gate /path/to/libvulkan_panfrost.so
```

`mali_icd.json.in` is the ICD manifest template for loader-based tests or an add-on. Replace
`@MALI_VULKAN_LIBRARY@` with the absolute library path and point the loader at it with
`VK_DRIVER_FILES` (or the older `VK_ICD_FILENAMES`). This was verified with the built PanVK through
the gate: the loader enumerated `Mali-G715 vendor=13b5`.

Verified on the Pixel 10a (Mali-G715 MC7) from Termux:

```
gate: 0x66055df100 (validated)
open: 3 (ok)
csf version: 0 (ok) 1.38
set flags: 0 (ok)
tracking mmap: 0x6606a12000 (ok)
mem alloc: 0 (ok) flags=0x200f gpu_va=0x41000
bo mmap: 0x66069f3000 (ok)
bo[0]=0x6b bo[4095]=0x6b
bo munmap: 0 (ok)
track munmap: 0 (ok)
close: 0 (ok)
```

This proves the environment handoff and forwarding on the host's Linux kernel. It does not prove
the iOS task's Darwin build, the app's SELinux domain, PanVK command submission, Metal, or scanout.

After the full `g615-v11-csf` series and both hook patches were applied, a native Termux build of
`libvulkan_panfrost.so` enumerated `Mali-G715 MC7 api=1.4.363 driver=109060195 vendor=13b5` both
through a synthesized `ONEIOS_GPU_GATE` and through a direct `/dev/mali0` open. A further probe
created a logical device, allocated a 4 KiB buffer, recorded `vkCmdFillBuffer(..., 0x12345678)`,
submitted it with a fence, and mapped back `w0=0x12345678 w1023=0x12345678`. A graphics probe also
drew a full-screen triangle into a 64x64 RGBA8 render target, copied it to a host buffer, and read
back `64 128 191 255` at the corner and center after adding the missing
`COLOR_ATTACHMENT_OUTPUT -> TRANSFER` barrier. The build needed
local-only Bionic workarounds (generic `libsync`, WSI pthread-cancellation stubs, and the missing
`gs_bo_pool` field), so it validates the kbase+hostcall compile, enumeration and a trivial GPU
submission, not the Darwin/Mach-O build.
