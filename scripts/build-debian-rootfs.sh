#!/usr/bin/env bash
# Build minimal Debian (armhf) microSD rootfs (LABEL=rainier-root) for BlackBerry Q5 (R094).
# Ultra-lean pocket sysadmin controller: NO Phosh/GNOME/GUI bloat.
# Pre-configures static USB gadget IP 172.16.42.1/24 on usb0 + auto-start sshd + BCM4334 fw + keyd.
# Host-only: outputs ext4 image to /mnt/c/bb10/out/rainier-sysadmin/rainier-debian-armhf.ext4.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C TZ=UTC

CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux"
MODROOT="${MODROOT:-$CACHE/rainier-kernel-7.3.8/modroot}"
FWDIR="${FWDIR:-/mnt/c/bb10/out/q5-firmware/brcm}"
OUT="${OUT:-/mnt/c/bb10/out/rainier-sysadmin}"
STAGE="${STAGE:-/var/tmp/rainier-debian-stage}"
TAR="${TAR:-$CACHE/rainier-debian-armhf.tar}"
IMG="$OUT/rainier-debian-armhf.ext4"
SUITE="${SUITE:-trixie}"
MIRROR="${MIRROR:-http://deb.debian.org/debian}"

mkdir -p "$OUT" "$CACHE"

if ! command -v mmdebstrap >/dev/null 2>&1; then
    echo "ERROR: mmdebstrap not found. Install in WSL: sudo apt-get update && sudo apt-get install -y mmdebstrap qemu-user-static" >&2
    exit 1
fi

PACKAGES="systemd,systemd-sysv,udev,dbus,kmod,iproute2,procps,psmisc,less,nano,systemd-timesyncd,openssh-server,wpasupplicant,dhcpcd,iw,wireless-regdb,iputils-ping,tmux,mosh,keyd,ca-certificates,curl,e2fsprogs,fdisk,dosfstools,sudo,evtest"

# Collect operator SSH public keys
PUBKEYS=$(mktemp)
trap 'rm -f "$PUBKEYS"' EXIT
for k in "$HOME/.ssh/id_ed25519.pub" "$HOME/.ssh/id_rsa.pub"; do
    [[ -f "$k" ]] && cat "$k" >> "$PUBKEYS"
done

if [[ ! -f "$TAR" || "${REBUILD_TAR:-0}" == "1" ]]; then
echo "=== Building minimal Debian ($SUITE / armhf) rootfs tar via mmdebstrap ==="
mmdebstrap --mode=unshare --architectures=armhf --variant=minbase \
    --aptopt='APT::Install-Recommends "false"' \
    --aptopt='Acquire::Retries "5"' \
    --dpkgopt='path-exclude=/usr/share/man/*' \
    --dpkgopt='path-exclude=/usr/share/doc/*' \
    --dpkgopt='path-exclude=/usr/share/locale/*' \
    --dpkgopt='path-exclude=/usr/share/info/*' \
    --components=main,non-free-firmware \
    --include="$PACKAGES" \
    --customize-hook='ln -sf /usr/share/zoneinfo/Etc/UTC "$1/etc/localtime"' \
    --customize-hook='echo Etc/UTC > "$1/etc/timezone"' \
    --customize-hook='echo rainier > "$1/etc/hostname" && printf "127.0.0.1\tlocalhost\n127.0.1.1\trainier\n" > "$1/etc/hosts"' \
    --customize-hook='rm -f "$1"/etc/ssh/ssh_host_*' \
    --customize-hook='mkdir -p "$1/etc/systemd/system/ssh.service.d" && printf "[Service]\nExecStartPre=\nExecStartPre=/usr/bin/ssh-keygen -A\nExecStartPre=/usr/sbin/sshd -t\n" > "$1/etc/systemd/system/ssh.service.d/10-hostkeys.conf"' \
    --customize-hook='mkdir -p "$1/etc/ssh/sshd_config.d" && printf "PermitRootLogin prohibit-password\nPasswordAuthentication no\nKbdInteractiveAuthentication no\n" > "$1/etc/ssh/sshd_config.d/10-rainier.conf"' \
    --customize-hook='mkdir -p "$1/etc/systemd/network" && printf "[Match]\nName=usb0\n\n[Network]\nAddress=172.16.42.1/24\nConfigureWithoutCarrier=yes\n" > "$1/etc/systemd/network/10-usb0.network"' \
    --customize-hook='printf "LABEL=rainier-root / ext4 noatime,errors=remount-ro,x-systemd.growfs 0 1\ntmpfs /tmp tmpfs defaults 0 0\n" > "$1/etc/fstab"' \
    --customize-hook='mkdir -p "$1/etc/keyd" && printf "[ids]\n*\n\n[main]\n# Hold Space for Ctrl, RightAlt (SYM) for symbol/nav layer\nrightalt = layer(sym)\n\n[sym]\nh = left\nj = down\nk = up\nl = right\nq = esc\nw = tab\n" > "$1/etc/keyd/default.conf"' \
    --customize-hook='chroot "$1" systemctl enable ssh.service systemd-networkd.service systemd-timesyncd.service keyd.service' \
    "$SUITE" "$TAR" "$MIRROR"
fi

if [[ "${SKIP_EXT4:-0}" == "1" ]]; then
    ls -lh "$TAR"
    exit 0
fi

echo "=== Assembling ext4 image (LABEL=rainier-root) ==="
unshare --map-auto --map-root-user --mount bash -c '
set -euo pipefail
rm -rf "'"$STAGE"'"
mkdir -p "'"$STAGE"'"
tar --numeric-owner --exclude="./dev/*" -xpf "'"$TAR"'" -C "'"$STAGE"'"

# Install SSH authorized_keys for root
mkdir -p "'"$STAGE"'/root/.ssh"
chmod 700 "'"$STAGE"'/root/.ssh"
cp "'"$PUBKEYS"'" "'"$STAGE"'/root/.ssh/authorized_keys"
chmod 600 "'"$STAGE"'/root/.ssh/authorized_keys"

# Install kernel modules if built
if [[ -d "'"$MODROOT"'/lib/modules" ]]; then
    mkdir -p "'"$STAGE"'/usr/lib/modules"
    cp -a --no-preserve=ownership "'"$MODROOT"'/lib/modules/." "'"$STAGE"'/usr/lib/modules/"
fi

# Stage Q5 BCM4334 Wi-Fi firmware into /lib/firmware/brcm/
if [[ -f "'"$FWDIR"'/firmware_bcm4334.bin" ]]; then
    mkdir -p "'"$STAGE"'/usr/lib/firmware/brcm"
    cp "'"$FWDIR"'/firmware_bcm4334.bin" "'"$STAGE"'/usr/lib/firmware/brcm/brcmfmac4334-sdio.bin"
    # BB10 itself picks the HSPA file on the SQR100-3 (/var/wlan/bcm_cfg.ini); ROW is for the LTE models
    cp "'"$FWDIR"'/bcm_cfg_bcm4334_rainierHSPA_8.ini" "'"$STAGE"'/usr/lib/firmware/brcm/brcmfmac4334-sdio.txt"
    cp "'"$FWDIR"'/bcm_cfg_bcm4334_rainierROW_8.ini" "'"$STAGE"'/usr/lib/firmware/brcm/brcmfmac4334-sdio.rainierROW.txt"
fi

MIB=1048576
USED=$(du -s --apparent-size -B1 "'"$STAGE"'" | cut -f1)
SIZE=$(( (USED * 5 / 4 + 128 * MIB + 64 * MIB - 1) / (64 * MIB) * (64 * MIB) ))
rm -f "'"$IMG"'"
mkfs.ext4 -q -L rainier-root -b 4096 -d "'"$STAGE"'" "'"$IMG"'" "$((SIZE / MIB))M"
rm -rf "'"$STAGE"'"
echo "Built '"$IMG"': $((SIZE / MIB)) MiB (used $((USED / MIB)) MiB)"
'
sha256sum "$IMG" > "$OUT/rainier-debian-armhf.ext4.sha256"
ls -lh "$IMG"
