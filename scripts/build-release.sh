#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build the files of a public release from this repository, with nothing of a phone
# in use. Host-only. Run in WSL or on Ubuntu, from a copy of the repository on a
# Linux path without your name in it (paths end up inside programs):
#
#   export XDG_CACHE_HOME=/var/tmp/rainier-release/cache
#   bash scripts/build-release.sh kernel|app|system|pack VERSION
#
# Needs what docs/BUILD.md lists, Docker, mmdebstrap, python3-pil, zip, and:
#   artifacts/upstream/bb2droid   bb2droid at commit 17f6313, with
#                                 devices/classic/bb10 copied to devices/rainier/bb10
#   $MESA                         the two Mesa builds of docs/GPU.md (folders
#                                 mesa-fd225 and mesa-fd225-apps, as below /opt)
#   $OUT                          a new, empty folder for the finished zips
#
# What must never get in: keys, Wi-Fi networks, machine ids, build paths, and files
# of BB10. scripts/check-release.py looks for them in the finished zips.
set -euo pipefail
export LC_ALL=C TZ=UTC
REPO=$(cd "$(dirname "$0")/.." && pwd)
CACHE="${XDG_CACHE_HOME:?set XDG_CACHE_HOME to a path without your name}/rainier-linux"
WHAT=${1:?kernel, app, system or pack}; VER=${2:?version}
MESA=${MESA:-/var/tmp/rainier-release/mesa}
OUT=${OUT:-/var/tmp/rainier-release/out}
KOUT="$CACHE/rainier-kernel-7.3.8"
ART="$REPO/artifacts/rainier-sysadmin"
CROSS=arm-linux-gnueabihf-
BB_VER=1.37.0
BB_SHA=3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4
FW=https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main
export KBUILD_BUILD_USER=rainier KBUILD_BUILD_HOST=release KBUILD_BUILD_VERSION="${KBUILD_BUILD_VERSION:-35}"
export KBUILD_BUILD_TIMESTAMP="${KBUILD_BUILD_TIMESTAMP:-$(date -u)}" INSTALL_MOD_STRIP=1
mkdir -p "$CACHE/downloads" "$OUT"

lf() { sed 's/\r$//' "$1" > "$2"; }
fresh() { mktemp -d "$CACHE/$1.XXXXXX"; }   # a new folder each time, nothing to clear

busybox() { # the first program of the kernel's start system: static, from source
    local t="$CACHE/downloads/busybox-$BB_VER.tar.bz2" b="$CACHE/busybox-$BB_VER" r="$CACHE/initramfs-ssh"
    [[ -f "$t" ]] || curl -fL -o "$t" "https://busybox.net/downloads/busybox-$BB_VER.tar.bz2"
    echo "$BB_SHA  $t" | sha256sum -c --quiet -
    if [[ ! -x "$b/busybox" ]]; then
        tar -xf "$t" -C "$CACHE"
        make -C "$b" -s ARCH=arm CROSS_COMPILE=$CROSS defconfig
        # tc does not build with current kernel headers, the SHA speed-ups only on x86
        sed -i -e 's/^# CONFIG_STATIC is.*/CONFIG_STATIC=y/' -e 's/^CONFIG_TC=y/# CONFIG_TC is not set/' \
            -e 's/^\(CONFIG_SHA[0-9]*_HWACCEL\)=y/# \1 is not set/' "$b/.config"
        (yes '' || true) | make -C "$b" -s ARCH=arm CROSS_COMPILE=$CROSS oldconfig > /dev/null
        make -C "$b" -s -j"$(nproc)" ARCH=arm CROSS_COMPILE=$CROSS busybox
    fi
    mkdir -p "$r"/{bin,sbin,dev,etc,lib,mnt,proc,run,sys,tmp}
    install -m 755 "$b/busybox" "$r/bin/busybox"
    ln -sf busybox "$r/bin/sh"
    lf "$REPO/initramfs-ssh/init" "$r/init"; chmod 755 "$r/init"
}

case $WHAT in
kernel)
    busybox
    bash "$REPO/scripts/build-sysadmin-kernel.sh"
    ;;
app)
    # the hand-off tools, the kernel in a boot bundle, and the BB10 app
    bash "$REPO/scripts/build-q5-bb10-tools.sh"
    bash "$REPO/scripts/pack-q5-bundle.sh"
    bash "$REPO/scripts/build-bb10-app.sh"
    ;;
system)
    camera="$CACHE/camera-target/armv7-unknown-linux-gnueabihf/release/camera"
    (cd "$REPO/tools/camera" && PATH="$HOME/.cargo/bin:$PATH" CARGO_TARGET_DIR="$CACHE/camera-target" \
        CARGO_TARGET_ARMV7_UNKNOWN_LINUX_GNUEABIHF_LINKER=${CROSS}gcc \
        RUSTFLAGS="--remap-path-prefix=$HOME/.cargo=/cargo --remap-path-prefix=$HOME/.rustup=/rustup --remap-path-prefix=$REPO=/src -Cstrip=symbols" \
        cargo build --locked --release --target armv7-unknown-linux-gnueabihf)
    S=$(fresh overlay)
    (cd "$REPO/rootfs-overlay" && find . -type f -print0) | while IFS= read -r -d '' f; do
        mkdir -p "$S/$(dirname "$f")"; lf "$REPO/rootfs-overlay/$f" "$S/$f"
    done
    lf "$REPO/scripts/extract-vb6955-patch.py" "$S/usr/local/bin/extract-vb6955-patch"
    install -m 755 "$camera" "$S/usr/local/bin/camera"
    chmod 755 "$S"/usr/local/bin/* "$S/root/.xinitrc"
    ln -s camera "$S/usr/local/bin/photo"
    for n in play rec radio vol; do ln -s q5-sound "$S/usr/local/bin/$n"; done
    mkdir -p "$S"/usr/local/{share,lib} "$S/usr/lib/modules" "$S/usr/lib/firmware/qcom" "$S/opt"
    python3 - "$REPO/docs/assets/q5-splash.png" "$S/usr/local/share/q5-splash.raw" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert('RGBA')
open(sys.argv[2], 'wb').write(im.tobytes('raw', 'BGRA'))
PY
    tar -C "$KOUT/modroot" --exclude=build --exclude=source -cf - lib/modules/7.3.8 | tar -C "$S/usr" -xf -
    # Adreno 225 microcode, which Qualcomm lets everyone pass on with these two texts
    for f in a225_pfp.fw a225_pm4.fw; do curl -fsL -o "$S/usr/lib/firmware/qcom/$f" "$FW/qcom/$f"; done
    (cd "$S/usr/lib/firmware/qcom" && sha256sum -c --quiet -) <<'EOS'
a3f169a7c873c8895d4bf0d4cc0ef3f3a83e33bd1b5a0e26eed67cde187f491c  a225_pfp.fw
b35674bf10c0e4235b8642e4bf995aa05758b349872c174123dab6ad0635c4c7  a225_pm4.fw
EOS
    cp "$REPO"/artifacts/upstream/bb2droid/LICENSES/{LICENSE,NOTICE}.qcom "$S/usr/lib/firmware/qcom/"
    cp -a "$MESA/mesa-fd225" "$MESA/mesa-fd225-apps" "$S/opt/"
    find "$S/opt" -type f -name '*.so*' -exec ${CROSS}strip --strip-unneeded {} +
    # search paths of the build machine that Meson left in the string table, unused
    python3 - "$S/opt" <<'PY'
import pathlib, re, sys
for p in pathlib.Path(sys.argv[1]).rglob('*.so*'):
    if p.is_symlink() or not p.is_file(): continue
    d = p.read_bytes()
    n = re.sub(rb'/home/[!-~]*', lambda m: b'X' * len(m.group()), d)
    if n != d: p.write_bytes(n); print('cleaned', p.name)
PY
    ln -s /opt/mesa-fd225/usr/local/lib/gbm "$S/usr/local/lib/gbm"
    D="$S/usr/share/doc/rainier-linux"; mkdir -p "$D"
    lf "$REPO/LICENSE" "$D/LICENSE"; lf "$REPO/docs/THIRD-PARTY.md" "$D/THIRD-PARTY.md"
    mkdir -p "$S/etc/rainier" "$S/etc/ssh/sshd_config.d" "$S/etc/wpa_supplicant"
    echo "$VER" > "$S/etc/rainier/release"
    echo sway > "$S/etc/rainier/desktop"
    printf 'PermitRootLogin prohibit-password\nPasswordAuthentication no\nKbdInteractiveAuthentication no\n' > "$S/etc/ssh/sshd_config.d/10-rainier.conf"
    printf 'ctrl_interface=/run/wpa_supplicant\nupdate_config=1\n' > "$S/etc/wpa_supplicant/wpa_supplicant.conf"
    printf 'LABEL=rainier-root / ext4 noatime,errors=remount-ro 0 1\ntmpfs /tmp tmpfs defaults 0 0\n' > "$S/etc/fstab"
    find "$S" -type d -exec chmod 755 {} +
    find "$S/etc" "$S/usr/share" -type f -exec chmod 644 {} +
    chmod 600 "$S/etc/wpa_supplicant/wpa_supplicant.conf"; chmod 700 "$S/root"
    tar -C "$S" --owner=0 --group=0 -cf "$CACHE/overlay.tar" .

    P="systemd,systemd-sysv,udev,dbus,dbus-x11,kmod,iproute2,procps,psmisc,less,nano,openssh-server,wpasupplicant,dhcpcd,iw,wireless-regdb,iputils-ping,ca-certificates,curl,e2fsprogs,fdisk,dosfstools,sudo,evtest,i2c-tools,tmux,htop,vim-tiny,git,mtr-tiny,iperf3,nmap,mosh,fastfetch,bluez,python3,libasound2t64,libasound2-data,libmpg123-0t64,libsndfile1,libwayland-egl1,sway,swaybg,swayidle,foot,xwayland,rofi,i3-wm,i3status,xfce4-terminal,scrot,xdotool,xinit,x11-xserver-utils,x11-xkb-utils,xserver-xorg-core,xserver-xorg-video-fbdev,xserver-xorg-input-evdev,xserver-xorg-input-libinput,fonts-dejavu-core,fonts-jetbrains-mono,libegl1,libgles2,libgl1,systemd-timesyncd,gnupg,zstd,xz-utils"
    # Made again when the package list changes. Licence files stay in, manuals do not.
    T="$CACHE/debian-$(echo "$P" | sha256sum | cut -c1-16).tar"
    [[ -s "$T" ]] || { mmdebstrap --mode=unshare --architectures=armhf --variant=minbase \
        --aptopt='APT::Install-Recommends "false"' --aptopt='Acquire::Retries "5"' \
        --dpkgopt='path-exclude=/usr/share/man/*' --dpkgopt='path-exclude=/usr/share/info/*' \
        --dpkgopt='path-exclude=/usr/share/locale/*' --dpkgopt='path-exclude=/usr/share/doc/*' \
        --dpkgopt='path-include=/usr/share/doc/*/copyright' \
        --components=main,non-free-firmware --include="$P" trixie "$T.new.tar" http://deb.debian.org/debian
        mv "$T.new.tar" "$T"; }
    T="$T" CACHE="$CACHE" OUT="$OUT" VER="$VER" unshare --map-auto --map-root-user --mount bash -euo pipefail -c '
        R=$(mktemp -d "$CACHE/root.XXXXXX"); chmod 755 "$R"
        # left out: device files, caches, logs, and what the phone makes at its first start
        tar --numeric-owner --exclude="./dev/*" --exclude="./etc/ssh/ssh_host_*" --exclude="./etc/machine-id" \
            --exclude="./var/lib/dbus/machine-id" --exclude="./etc/resolv.conf" --exclude="./var/lib/systemd/random-seed" \
            --exclude="./var/cache/apt/*" --exclude="./var/lib/apt/lists/*" --exclude="./var/log/*" --exclude="./tmp/*" \
            --exclude="./etc/shadow-" --exclude="./etc/passwd-" --exclude="./etc/group-" --exclude="./etc/gshadow-" \
            --exclude="./root/.bash_history" -xpf "$T" -C "$R"
        tar -xpf "$CACHE/overlay.tar" -C "$R" --keep-directory-symlink
        mkdir -p "$R/var/cache/apt/archives/partial" "$R/var/lib/apt/lists/partial"
        : > "$R/etc/machine-id"; : > "$R/etc/resolv.conf"
        ln -sf /usr/share/zoneinfo/Etc/UTC "$R/etc/localtime"; echo Etc/UTC > "$R/etc/timezone"
        echo q5 > "$R/etc/hostname"; printf "127.0.0.1\tlocalhost\n127.0.1.1\tq5\n" > "$R/etc/hosts"
        printf "deb http://deb.debian.org/debian trixie main non-free-firmware\ndeb http://deb.debian.org/debian trixie-updates main non-free-firmware\ndeb http://deb.debian.org/debian-security trixie-security main non-free-firmware\n" > "$R/etc/apt/sources.list"
        # no password opens any account; the phone itself opens a root shell
        sed -i -E "s/^root:[^:]*:/root:*:/" "$R/etc/shadow"
        depmod -b "$R" 7.3.8
        chroot "$R" dpkg-query -W -f "\${binary:Package}\t\${Version}\t\${source:Package}\t\${source:Version}\n" > "$OUT/debian-packages-$VER.txt"
        cp "$OUT/debian-packages-$VER.txt" "$R/usr/share/doc/rainier-linux/debian-packages.txt"
        USED=$(du -s --apparent-size -B1 "$R" | cut -f1); SIZE=$(( USED * 5 / 4 / 1048576 + 192 ))
        mke2fs -F -q -t ext4 -L rainier-root -b 4096 -m 1 -E lazy_itable_init=0,lazy_journal_init=0 -d "$R" "$CACHE/system.new" "${SIZE}M"
        mv "$CACHE/system.new" "$CACHE/system.img"'
    ls -l "$CACHE/system.img"
    ;;
pack)
    B="rainier-linux-$VER"; W=$(fresh pack); mkdir -p "$W/card/linux" "$W/app" "$W/kernel" "$W/sources"
    [[ -z "$(find "$OUT" -name '*.zip' -print -quit)" ]] || { echo "$OUT has zips already; set OUT to a new folder" >&2; exit 1; }
    # --- card image: FAT32 for BB10 and the PC, ext4 for Linux
    cp "$ART/bb10/rainier-boot.bundle" "$W/card/linux/"
    sed 's/\r$//; s/$/\r/' "$REPO/docs/release/CARD-README.txt" > "$W/card/linux/README.txt"
    truncate -s 256M "$W/fat.img"
    docker image inspect rainier-fat > /dev/null 2>&1 || printf 'FROM alpine:3.20\nRUN apk add --no-cache mtools dosfstools\n' | docker build -q -t rainier-fat - > /dev/null
    docker run --rm --network none -u "$(id -u):$(id -g)" -v "$W:/w" -w /w rainier-fat \
        sh -ec 'mkfs.vfat -F 32 -h 2048 -n Q5LINUX fat.img > /dev/null; mcopy -s -i fat.img card/linux ::/; mdir -/ -i fat.img ::/'
    I="$W/$B.img"; s=$(stat -c%s "$CACHE/system.img")
    truncate -s $((257 * 1048576 + s)) "$I"
    printf 'label: dos\nstart=2048, size=524288, type=c\nstart=526336, type=83\n' | /usr/sbin/sfdisk -q "$I"
    dd if="$W/fat.img" of="$I" bs=1M seek=1 conv=notrunc,sparse status=none
    dd if="$CACHE/system.img" of="$I" bs=1M seek=257 conv=notrunc,sparse status=none
    # --- kernel alone, for a card that already has the system
    cp "$ART/bb10/rainier-boot.bundle" "$ART/linux.config" "$W/kernel/"
    tar -C "$KOUT/modroot" --exclude=build --exclude=source --owner=0 --group=0 -czf "$W/kernel/modules-7.3.8.tar.gz" lib/modules/7.3.8
    cp "$CACHE/linux-7.3.8-rainier/COPYING" "$W/kernel/COPYING.txt"; cp "$CACHE/linux-7.3.8-rainier/LICENSES/preferred/GPL-2.0" "$W/kernel/GPL-2.0.txt"
    lf "$REPO/docs/release/KERNEL-README.txt" "$W/kernel/README.txt"
    # --- BB10 app
    cp "$ART/bb10/start-linux.bar" "$W/app/"
    lf "$REPO/bb10-app/NOTICE" "$W/app/NOTICE.txt"; lf "$REPO/bb10-app/LICENSE-Apache-2.0.txt" "$W/app/LICENSE-Apache-2.0.txt"; lf "$REPO/LICENSE" "$W/app/LICENSE-MIT.txt"
    lf "$REPO/docs/release/install-app.sh" "$W/app/install-app.sh"; chmod 755 "$W/app/install-app.sh"
    lf "$REPO/docs/release/install-job.sh" "$W/app/install-job.sh"
    sed 's/\r$//; s/$/\r/' "$REPO/docs/release/install-app.bat" > "$W/app/install-app.bat"
    # --- sources of the GPL programs built here; Debian's are at snapshot.debian.org
    cp "$CACHE/downloads/linux-7.3.8.tar.xz" "$CACHE/downloads/busybox-$BB_VER.tar.bz2" "$W/sources/"
    cp "$CACHE/busybox-$BB_VER/.config" "$W/sources/busybox.config"
    cp "$ART/linux.config" "$OUT/debian-packages-$VER.txt" "$W/sources/"
    mkdir "$W/sources/rainier-linux"
    (cd "$REPO" && tar --exclude=__pycache__ --exclude=target -cf - kernel mesa scripts initramfs-ssh rootfs-overlay bb10-app tools/camera LICENSE docs/BUILD.md docs/GPU.md docs/THIRD-PARTY.md docs/release docs/assets/q5-splash.png) | tar -xf - -C "$W/sources/rainier-linux"
    for d in kernel app sources; do lf "$REPO/docs/THIRD-PARTY.md" "$W/$d/THIRD-PARTY.md"; done
    find "$W" -exec touch -d "$(date -u +%F)" {} +
    (cd "$W" && zip -qX9 "$OUT/$B-sdcard.zip" "$B.img")
    for d in kernel app sources; do n=$d; [[ $d == app ]] && n=start-linux-app
        mv "$W/$d" "$W/$B-$n"; (cd "$W" && zip -qXr9 "$OUT/$B-$n.zip" "$B-$n"); done
    (cd "$OUT" && sha256sum "$B"-*.zip > SHA256SUMS.txt)
    ls -l "$OUT"; cat "$OUT/SHA256SUMS.txt"
    ;;
*) echo "kernel, app, system or pack" >&2; exit 2 ;;
esac
