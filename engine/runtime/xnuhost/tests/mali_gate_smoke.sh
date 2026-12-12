#!/bin/sh
# Build and run the phone-side GPU gate smoke test (tests/mali_gate_test.c and
# tests/mali_gate_shim.c). Needs an aarch64 Android toolchain (Termux clang or the NDK) and a
# phone with /dev/mali0.
#
#   tests/mali_gate_smoke.sh
#   tests/mali_gate_smoke.sh ./panvk_probe ./libvulkan_panfrost-android-aarch64.so
#
# The second form preloads the shim, which routes an Android/Linux PanVK library's /dev/mali0
# calls through the gate. The guest Mach-O build needs the Darwin/Linux translation described in
# docs/mali-guest-panvk.md; this harness does not.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
cc=${CC:-clang}
ld=${LD:-ld.lld}
objcopy=${OBJCOPY:-llvm-objcopy}
out=${OUT:-$root/build/android}

mkdir -p "$out"
"$cc" -Wall -Wextra -Werror -I"$root/include" -I"$root/src" -I"$root/stub" \
  -I"$root/../loader/include" -I"$root/../bridges/include" \
  -I"$root/../../drivers/bridge" -I"$root/../../drivers/camera" \
  -O2 -ffreestanding -fno-builtin -fno-stack-protector -fpie -fvisibility=hidden \
  -mgeneral-regs-only -fno-jump-tables -mbranch-protection=none -fno-asynchronous-unwind-tables \
  -c "$root/stub/stub.c" -o "$out/stub.o"
"$ld" -T "$root/stub/stub.ld" -static --no-dynamic-linker -o "$out/stub.elf" "$out/stub.o"
"$objcopy" -O binary "$out/stub.elf" "$out/stub.bin"

"$cc" -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter "$here/mali_gate_test.c" -o "$out/mali_gate_test"
"$cc" -std=gnu11 -O2 -fPIC -shared -Wall -Wextra -Wno-unused-parameter "$here/mali_gate_shim.c" -o "$out/libmaligate.so"

if [ "$#" -gt 0 ]; then
  XS_STUB_BIN="$out/stub.bin" LD_PRELOAD="$out/libmaligate.so" "$@"
else
  "$out/mali_gate_test" "$out/stub.bin"
fi
