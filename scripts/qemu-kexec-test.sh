#!/usr/bin/env bash
# Test CPU1 off/on and q5-kexec in QEMU: Rainier SMP code, BB10's real park
# stub, the Q5's memory map and load addresses. Host-only.
#
# QEMU has no caches and no TrustZone here: cache maintenance, the watchdog
# hand-over, the screen, USB and the DSP are only tested on the phone.
#
#   qemu-kexec-test.sh ZIMAGE PYTHON.tar
# ZIMAGE is a build of the tree with ARCH_VIRT, SERIAL_AMBA_PL011_CONSOLE,
# VIRTIO_MMIO and VIRTIO_BLK added and INITRAMFS_SOURCE empty; PYTHON.tar an armhf python3 with ctypes.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
REPO=$(cd "$(dirname "$0")/.." && pwd)
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux"
ZIMAGE=$1 PYTAR=$2
LOADER="$REPO/artifacts/upstream/bb2droid/bb10/loader"
DTC="$CACHE/rainier-kernel-7.3.8/scripts/dtc/dtc"
W="$CACHE/kexec-qemu"
rm -rf "$W"; mkdir -p "$W/root"; cd "$W"
X=arm-linux-gnueabihf-

# The park stub, as handoff-loader copies it.
${X}gcc -c -I "$LOADER" -o crit.o "$LOADER/loader-crit.S"
read -r start end < <(${X}nm crit.o | awk '$3=="crit_park_real"{s=$1} $3=="crit_park_end_real"{e=$1} END{print s, e}')
${X}objcopy -O binary -j .text.crit crit.o crit.bin
dd if=crit.bin of=stub.bin bs=1 skip=$((16#$start)) count=$((16#$end - 16#$start)) status=none
tr -d '\r' < "$REPO/scripts/qemu-kexec/shim.S" > shim.S
${X}gcc -nostdlib -static -Wl,-Ttext=0x91000000 -Wl,--build-id=none -o shim.elf shim.S

# "virt" with the Q5's memory banks and CPU1 in the park page.
M=(-machine virt,highmem=off -cpu cortex-a15 -smp 2 -m 3G -accel tcg -nic none -display none)
qemu-system-arm "${M[@]}" -machine dumpdtb=virt.dtb 2>/dev/null
"$DTC" -q -I dtb -O dts virt.dtb | sed \
    -e 's/enable-method = "psci"/enable-method = "qcom,rainier-park-smp"/' \
    -e 's/reg = <0x00 0x40000000 0x00 0xc0000000>/reg = <0x00 0x90000000 0x00 0x2f100000 0x00 0xc0000000 0x00 0x40000000>/' > q.dts
[[ $(grep -c rainier-park-smp q.dts) -eq 2 ]]
grep -q 0x2f100000 q.dts
"$DTC" -q -I dts -O dtb -o q.dtb q.dts
fdtput -r q.dtb /psci       # PSCI would win over the Rainier code
cp "$ZIMAGE" zImage-dtb; truncate -s %4 zImage-dtb; cat q.dtb >> zImage-dtb

tar -xf "$PYTAR" -C root
mkdir -p root/{bin,proc,sys,dev,tmp,usr/local/bin}
cp "$CACHE/initramfs-ssh/bin/busybox" root/bin/
cp "$CACHE"/initramfs-ssh/lib/ld-musl-* root/lib/
tr -d '\r' < "$REPO/scripts/qemu-kexec/init" > root/test-init; chmod 755 root/test-init
tr -d '\r' < "$REPO/rootfs-overlay/usr/local/bin/q5-kexec" > root/usr/local/bin/q5-kexec
cp zImage-dtb root/
mke2fs -q -t ext4 -d root -F root.img 256M

CMD="rainier_smp=boot q20_park=0xbff7b000 console=ttyAMA0 earlycon=pl011,0x9000000 rdinit=/none root=/dev/vda rw init=/test-init panic=-1 ${EXTRA:-} boot=1"
python3 - "$CMD" <<'P'
import importlib.machinery, importlib.util, sys
l = importlib.machinery.SourceFileLoader("k", "root/usr/local/bin/q5-kexec")
m = importlib.util.module_from_spec(importlib.util.spec_from_loader("k", l)); l.exec_module(m)
open("atags.bin", "wb").write(m.atags(sys.argv[1]))
P
# Without PSCI the guest cannot power off: stop QEMU at the last word.
timeout 200 qemu-system-arm "${M[@]}" -monitor none -serial file:serial.log -no-reboot \
    -kernel shim.elf \
    -device loader,file=zImage-dtb,addr=0x92000000,force-raw=on \
    -device loader,file=atags.bin,addr=0x91ff9000,force-raw=on \
    -drive if=none,file=root.img,format=raw,id=d -device virtio-blk-device,drive=d </dev/null &
Q=$!
while kill -0 $Q 2>/dev/null && ! grep -aqE "TEST (DONE|FAIL)|Kernel panic" serial.log 2>/dev/null; do sleep 0.5; done
sleep 1; kill $Q 2>/dev/null || true; wait $Q 2>/dev/null || true
echo "=== RESULT ==="
grep -a "TEST" serial.log
! grep -aq "TEST FAIL" serial.log && grep -aq "TEST DONE" serial.log && echo PASS
