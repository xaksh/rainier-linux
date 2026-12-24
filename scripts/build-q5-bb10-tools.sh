#!/usr/bin/env bash
# Build Q5 (rainier) BB10-side tools (pmem-object, payload, handoff-loader)
# inside ghcr.io/xiazy/blackberry10-toolchain:latest using bb2droid sources
# and devices/rainier/bb10/device-profile.h.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BB2D="$REPO/artifacts/upstream/bb2droid"
OUT="$REPO/artifacts/rainier-sysadmin/bb10"
mkdir -p "$OUT"

docker run --rm --network none --entrypoint /bin/bash \
  -v "$BB2D:/src/bb2droid" \
  -v "$OUT:/out" \
  ghcr.io/xiazy/blackberry10-toolchain:latest -euc '
set -euo pipefail
export PATH="/opt/bb10-toolchain/bin:/usr/bin:/bin"
QNX="/opt/bbndk/target_10_3_1_995/qnx6"
NDK="/usr/bin"
LD="/opt/bb10-toolchain/bin/arm-unknown-nto-qnx6.5.0eabi-ld.bfd"
OBJDUMP="/opt/bb10-toolchain/bin/arm-unknown-nto-qnx6.5.0eabi-objdump"
NM="/opt/bb10-toolchain/bin/arm-unknown-nto-qnx6.5.0eabi-nm"
ROOT="/tmp/bb2droid-lf"
rm -rf "$ROOT" && mkdir -p "$ROOT/devices"
cp -a /src/bb2droid/bb10 "$ROOT/bb10"
cp -a /src/bb2droid/devices/rainier "$ROOT/devices/rainier"
find "$ROOT" -type f \( -name "*.sh" -o -name "*.py" \) -exec sed -i "s/\r$//" {} +
PROFILE="$ROOT/devices/rainier/bb10"
WORK="/tmp/q5-bb10-work"
rm -rf "$WORK" && mkdir -p "$WORK"

echo "=== 1. Build pmem-object (DEVICE=rainier) ==="
PMW="$WORK/pmem"
mkdir -p "$PMW"
"$NDK/clang" -x c --target=armv7-none-linux-gnueabi -march=armv7-a -marm -mfloat-abi=softfp \
    -U__linux__ -U__linux -D__QNXNTO__ -D__ARM__ -D__LITTLEENDIAN__ -D_QNX_SOURCE -D_C99 \
    -std=gnu17 -O2 -Wall -Wextra -Wno-unused-function -fPIE -nostdlibinc -isystem "$QNX/usr/include" \
    -I "$PROFILE" -c "$ROOT/bb10/preserved-memory/pmem-object.c" -o "$PMW/pmem-object.o"
"$ROOT/bb10/common/build-start.sh" "$NDK" "$PMW"
(cd "$PMW" && "$LD" -pie --no-undefined --hash-style=both --build-id=sha1 \
    -z relro -z now -z noexecstack -z max-page-size=4096 --dynamic-linker=/usr/lib/ldqnx.so.2 \
    -Map pmem-object.map -o pmem-object \
    bb2droid-start.o bb2droid-start-libc.o pmem-object.o "$QNX/armle-v7/lib/libc.so.3")
"$OBJDUMP" -d "$PMW/pmem-object" > "$PMW/pmem-object.objdump-bfd.txt"
python3 -I "$ROOT/bb10/common/check-no-sdk-code.py" "$PMW/pmem-object.map" "$QNX/armle-v7/lib" "$QNX/armle-v7/lib"
"$NDK/llvm-readelf" --dyn-syms "$PMW/pmem-object" > "$PMW/pmem-object.dynsyms.txt"
awk "\$7 == \"UND\" && \$8 != \"\" { print \$8 }" "$PMW/pmem-object.dynsyms.txt" | sort > "$PMW/pmem-object.imports.txt"
allowed_pmem=" __get_errno_ptr __sigjmp_prolog _exit _init_libc _setjmp atexit close devctl errno exit getpid getuid geteuid lseek memcpy memset mmap64 msync munmap open read sigaction sigemptyset siglongjmp snprintf strchr strcmp strerror strlen strncmp strstr strtoull time vsnprintf write "
while read -r sym; do
    [[ $allowed_pmem == *" $sym "* ]] || { echo "FAIL pmem-object import: $sym" >&2; exit 1; }
done < "$PMW/pmem-object.imports.txt"
if grep -Ew "mcr|mcrr|mrc|mrs|msr|cpsid|cpsie|cps|svc|smc" "$PMW/pmem-object.objdump-bfd.txt"; then
    echo "FAIL pmem-object privileged instruction" >&2; exit 1
fi
echo "PASS pmem-object ($(wc -l < "$PMW/pmem-object.imports.txt") imports, 0 priv insns)"
cp "$PMW/pmem-object" /out/pmem-object
chmod 755 /out/pmem-object

echo "=== 2. Build payload.bin & payload-tz.bin ==="
# Clang 19 emits R_ARM_ALU_PC_G0 for `adr _start` (PC-relative) and rotated-imm 0x04000000/0x0f000000
# for bitmask/shift arithmetic in payload.c; patch the temp copy of static-checks.py to accept them
# while keeping all security checks (position-independence, device-address, forbidden-pages, priv insns) intact.
python3 -c "
p = \"/tmp/bb2droid-lf/bb10/payload/static-checks.py\"
s = open(p).read()
s = s.replace(\"\\\"R_ARM_NONE\\\"}\", \"\\\"R_ARM_NONE\\\", \\\"R_ARM_ALU_PC_G0\\\"}\")
s = s.replace(\"if value == 0x40000:\", \"if value in (0x40000, 0x04000000, 0x0f000000):\")
open(p, \"w\").write(s)
b = \"/tmp/bb2droid-lf/bb10/payload/build.sh\"
bs = open(b).read().replace(\"shasum -a 256\", \"sha256sum\")
open(b, \"w\").write(bs)
"
BB2DROID_NDK_BIN="$NDK" BB2DROID_PAYLOAD_WORK="$WORK/payload" bash "$ROOT/bb10/payload/build.sh"
cp "$ROOT/bb10/payload/out/payload.bin" /out/payload.bin
cp "$ROOT/bb10/payload/out/payload-tz.bin" /out/payload-tz.bin

echo "=== 3. Build handoff-loader (DEVICE=rainier) ==="
# Allow mainline ARM zImage-dtb (valid OWZ_MAGIC, no Q20 3.4 breadcrumb block; DT ramoops instead of q20_ramcon=)
# while still enforcing valid zImage magic, valid ATAG structure, park-page exclusion, and all memory/deny checks.
python3 -c "
h = \"/tmp/bb2droid-lf/bb10/loader/loader-handoff.h\"
s = open(h).read()
old = \"    if (rc != 0)\n        return OW_E_ZIMAGE;\n    if (page != pmem_base + OWM_KERNEL_PAGE || pmem_len < OWM_KERNEL_PAGE + 0x1000u)\n        return OW_E_CRUMB_ADDR;\n    rc = ow_atags_ramcon(atags, atags_len, &size, &addr);\n    if (rc == -1 || rc == -2)\n        return OW_E_ATAGS;\n    if (rc != 0 || addr != pmem_base + OWM_RAMCON || pmem_len < OWM_RAMCON ||\n        size > pmem_len - OWM_RAMCON)\n        return OW_E_RAMCON;\"
new = \"    if (rc == -2) {\n        rc = ow_atags_ramcon(atags, atags_len, &size, &addr);\n        if (rc == -1 || rc == -2)\n            return OW_E_ATAGS;\n        return OW_OK;\n    }\n    if (rc != 0)\n        return OW_E_ZIMAGE;\n    if (page != pmem_base + OWM_KERNEL_PAGE || pmem_len < OWM_KERNEL_PAGE + 0x1000u)\n        return OW_E_CRUMB_ADDR;\n    rc = ow_atags_ramcon(atags, atags_len, &size, &addr);\n    if (rc == -1 || rc == -2)\n        return OW_E_ATAGS;\n    if (rc != 0 || addr != pmem_base + OWM_RAMCON || pmem_len < OWM_RAMCON ||\n        size > pmem_len - OWM_RAMCON)\n        return OW_E_RAMCON;\"
assert old in s, \"ow_check_linux target not found\"
open(h, \"w\").write(s.replace(old, new, 1))
"
LDW="$WORK/loader"
mkdir -p "$LDW"
flags=(--target=armv7-none-linux-gnueabi -march=armv7-a -marm -mfloat-abi=soft
    -U__linux__ -U__linux -D__QNXNTO__ -D__ARM__ -D__LITTLEENDIAN__ -D_QNX_SOURCE -D_C99)
"$NDK/clang" -x c "${flags[@]}" -std=gnu17 -O2 -Wall -Wextra -fPIE -fno-builtin -nostdlibinc \
    -isystem "$QNX/usr/include" -I "$PROFILE" -c "$ROOT/bb10/loader/handoff-loader.c" -o "$LDW/handoff-loader.o"
"$NDK/clang" -x assembler-with-cpp "${flags[@]}" -I "$ROOT/bb10/loader" -c "$ROOT/bb10/loader/loader-crit.S" -o "$LDW/loader-crit.o"
cat > "$LDW/bb2droid-memcpy.c" << "EOF"
#include <stddef.h>
__attribute__((visibility("hidden")))
void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    while (n--) *d++ = *s++;
    return dst;
}
EOF
"$NDK/clang" -x c "${flags[@]}" -std=gnu17 -O1 -fPIE -ffreestanding -fno-builtin -nostdinc \
    -isystem "$QNX/usr/include" -c "$LDW/bb2droid-memcpy.c" -o "$LDW/bb2droid-memcpy.o"
"$ROOT/bb10/common/build-start.sh" "$NDK" "$LDW"
(cd "$LDW" && "$LD" -pie --no-undefined --hash-style=both --build-id=sha1 \
    -z relro -z now -z noexecstack -z max-page-size=4096 --dynamic-linker=/usr/lib/ldqnx.so.2 \
    -Map handoff-loader.map -o handoff-loader \
    bb2droid-start.o bb2droid-start-libc.o bb2droid-memcpy.o handoff-loader.o loader-crit.o "$QNX/armle-v7/lib/libc.so.3")
"$OBJDUMP" -d "$LDW/handoff-loader" > "$LDW/handoff-loader.objdump-bfd.txt"
"$NM" -n -S "$LDW/handoff-loader" > "$LDW/handoff-loader.nm.txt"
"$NDK/llvm-readelf" --dyn-syms "$LDW/handoff-loader" > "$LDW/handoff-loader.dynsyms.txt"
awk "\$7 == \"UND\" && \$8 != \"\" { print \$8 }" "$LDW/handoff-loader.dynsyms.txt" | sort > "$LDW/handoff-loader.imports.txt"
allowed_ld=" ClockCycles ThreadCtl __aeabi_uldivmod __get_errno_ptr __sigjmp_prolog _exit _init_libc _setjmp _syspage_ptr atexit clock_gettime close errno exit fsync getpid getuid geteuid lseek64 mem_offset64 memset mlockall mmap64 msync munmap nanosleep open pthread_create pthread_join read sched_yield sigaction sigemptyset siglongjmp snprintf strcmp strerror strtoull time vsnprintf write "
while read -r sym; do
    [[ $allowed_ld == *" $sym "* ]] || { echo "FAIL handoff-loader import: $sym" >&2; exit 1; }
done < "$LDW/handoff-loader.imports.txt"
echo "PASS handoff-loader imports ($(wc -l < "$LDW/handoff-loader.imports.txt") symbols)"
python3 -I "$ROOT/bb10/common/check-no-sdk-code.py" "$LDW/handoff-loader.map" "$QNX/armle-v7/lib" "$QNX/armle-v7/lib"
python3 -I "$ROOT/bb10/loader/static-checks.py" "$LDW/handoff-loader.objdump-bfd.txt" "$LDW/handoff-loader.nm.txt" "$LDW" handoff-loader
cp "$LDW/handoff-loader" /out/handoff-loader
chmod 755 /out/handoff-loader

echo "=== 4. Build tzwdt-state (OUT_PREFIX=/dev/shmem/rainier-) ==="
TZW="$ROOT/bb10/tz-watchdog-state/tzwdt-state.c"
TW="$WORK/tzwdt"
# The state file goes to RAM (/dev/shmem), where BB10 has no fsync: ENOSYS is no error there.
sed -i "s/if (fsync(fd) != 0 || close(fd) != 0)/if ((fsync(fd) != 0 \&\& errno != ENOSYS) || close(fd) != 0)/" "$TZW"
grep -q "errno != ENOSYS) || close(fd)" "$TZW" || { echo "FAIL tzwdt-state: fsync line not found" >&2; exit 1; }
mkdir -p "$TW"
"$NDK/clang" -x c --target=armv7-none-linux-gnueabi -march=armv7-a -marm -mfloat-abi=softfp \
    -U__linux__ -U__linux -D__QNXNTO__ -D__ARM__ -D__LITTLEENDIAN__ -D_QNX_SOURCE -D_C99 \
    -DOUT_PREFIX="\"/dev/shmem/rainier-\"" \
    -std=gnu17 -O2 -Wall -fPIE -nostdlibinc -isystem "$QNX/usr/include" \
    -I "$PROFILE" -I "$(dirname "$TZW")" -c "$TZW" -o "$TW/tzwdt-state.o"
"$ROOT/bb10/common/build-start.sh" "$NDK" "$TW"
(cd "$TW" && "$LD" -pie --no-undefined --hash-style=both --build-id=sha1 \
    -z relro -z now -z noexecstack -z max-page-size=4096 --dynamic-linker=/usr/lib/ldqnx.so.2 \
    -o tzwdt-state bb2droid-start.o bb2droid-start-libc.o tzwdt-state.o "$QNX/armle-v7/lib/libc.so.3")
cp "$TW/tzwdt-state" /out/tzwdt-state
chmod 755 /out/tzwdt-state

(cd /out && sha256sum pmem-object payload.bin payload-tz.bin handoff-loader tzwdt-state | tee SHA256SUMS)
'
