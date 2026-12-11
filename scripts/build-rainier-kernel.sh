#!/usr/bin/env bash
# Build the Rainier kernel, the R094 reference DTB and the emulation probe
# initramfs. Host-only: this script never contacts or modifies a handset.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin LC_ALL=C TZ=UTC
repo=$(cd "$(dirname "$0")/.." && pwd)
source "$repo/kernel/sources.env"
cache=${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux
src="$cache/linux-$LINUX_VERSION"
profile="${1:-qemu}"
fragment="$repo/kernel/config/rainier-$profile.fragment"
[[ -f "$fragment" ]] || { echo "No config fragment for profile '$profile' at $fragment" >&2; exit 1; }
config_id=$( (cat "$fragment"; echo "$LINUX_SHA256 $LINUX_DEFCONFIG") | sha256sum | cut -c1-16)
out="$cache/rainier-kernel-$profile-$LINUX_VERSION-$config_id"
images="$repo/artifacts/rainier${profile:+-$profile}"
[[ "$profile" == qemu ]] && images="$repo/artifacts/rainier"
dts="$repo/kernel/qcom-msm8960-rainier-r094.dts"
dtb_name="qcom-msm8960-rainier-r094.dtb"
if [[ "$profile" == device ]]; then
    # First-boot tree: enables GSBI9 + earlycon, otherwise the R094 reference.
    dts="$repo/kernel/qcom-msm8960-rainier-r094-boot.dts"
    dtb_name="qcom-msm8960-rainier-r094-boot.dtb"
fi
[[ "$cache" != *[[:space:]]* ]] || { echo "Choose a Linux cache path without spaces using XDG_CACHE_HOME" >&2; exit 1; }
mkdir -p "$cache/downloads" "$images"
exec 9>"$cache/rainier-kernel.lock"
flock 9

archive="$cache/downloads/linux-$LINUX_VERSION.tar.xz"
if [[ ! -f "$archive" ]]; then
    curl --fail --location --retry 3 --silent --show-error --output "$archive.part" "$LINUX_URL"
    mv "$archive.part" "$archive"
fi
echo "$LINUX_SHA256  $archive" | sha256sum --check --quiet -
if [[ ! -f "$src/Makefile" ]]; then
    temp=$(mktemp -d "$cache/linux.XXXXXX")
    trap 'rm -rf -- "$temp"' EXIT
    tar -xJf "$archive" -C "$temp"
    mv "$temp/linux-$LINUX_VERSION" "$src"
    rm -rf -- "$temp"
    trap - EXIT
fi

# Apply out-of-tree board patches idempotently (e.g. the AP watchdog
# takeover, kernel/patches/0001-...). The device profile's config fragment
# enables symbols those patches define, so a clean cache must get them
# before merge_config/olddefconfig or the config check below fails.
for p in "$repo"/kernel/patches/*.patch; do
    [[ -e "$p" ]] || continue
    if (cd "$src" && patch -p1 -R --dry-run -s < "$p") >/dev/null 2>&1; then
        echo "kernel patch already applied: $(basename "$p")"
    else
        echo "applying kernel patch: $(basename "$p")"
        (cd "$src" && patch -p1 -N -s < "$p")
    fi
done

export ARCH=arm CROSS_COMPILE
export KBUILD_BUILD_USER=rainier KBUILD_BUILD_HOST=rainier
export KBUILD_BUILD_TIMESTAMP="$(date -u -d @"$(stat -c %Y "$src/Makefile")")"
export SOURCE_DATE_EPOCH=$(stat -c %Y "$src/Makefile")
kmake=(make -C "$src" "O=$out" -j"$(nproc)")
if [[ ! -f "$out/.config" ]]; then
    mkdir -p "$out"
    # The kernel's merge_config.sh word-splits its merge-file list (MERGE_LIST=$*),
    # so the fragment path must not contain spaces. Stage an identical copy in the
    # space-free cache and merge that; the repo fragment stays the pinned input.
    staged_fragment="$cache/merge-fragment-$config_id.fragment"
    cp "$fragment" "$staged_fragment"
    (cd "$src" && scripts/kconfig/merge_config.sh -O "$out" -m "arch/arm/configs/$LINUX_DEFCONFIG" "$staged_fragment" >/dev/null)
fi
# Sync non-interactively even when .config already exists: applying
# kernel/patches/ adds Kconfig symbols that a stale .config would otherwise
# prompt for and hang an unattended build. olddefconfig keeps existing values
# and takes defaults for new symbols.
"${kmake[@]}" -s olddefconfig
# Fail if Kconfig silently dropped a requested option.
while IFS= read -r line; do
    [[ $line == CONFIG_* ]] || continue
    grep -qxF "$line" "$out/.config" || { echo "Kernel config lacks $line" >&2; exit 1; }
done < "$fragment"
"${kmake[@]}" zImage scripts_dtc
[[ -x "$out/usr/gen_init_cpio" ]] || "${kmake[@]}" usr/
[[ -x "$out/usr/gen_init_cpio" ]] || { echo "Kernel build did not produce usr/gen_init_cpio" >&2; exit 1; }

# The R094 DTB is compiled out of tree against the pinned SoC description.
# -I "$repo/kernel" lets the first-boot wrapper #include the reference tree.
qcom="$src/arch/arm/boot/dts/qcom"
"${CROSS_COMPILE}cpp" -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P \
    -I "$repo/kernel" -I "$qcom" -I "$src/include" -I "$src/scripts/dtc/include-prefixes" \
    -o "$out/$dtb_name.pp" "$dts"
"$out/scripts/dtc/dtc" -q -I dts -O dtb -i "$repo/kernel" -i "$qcom" \
    -o "$out/$dtb_name" "$out/$dtb_name.pp"

# Probe initramfs: a single static PID 1, assembled deterministically.
"${CROSS_COMPILE}gcc" -static -Os -Wall -Wextra -Werror \
    -o "$out/rainier-probe" "$repo/boot/probe/rainier-probe.c"
"${CROSS_COMPILE}strip" "$out/rainier-probe"
printf '%s\n' 'dir /dev 0755 0 0' 'nod /dev/console 0600 0 0 c 5 1' \
    'dir /proc 0555 0 0' 'dir /sys 0555 0 0' \
    "file /init $out/rainier-probe 0755 0 0" > "$out/probe.list"
"$out/usr/gen_init_cpio" -t "$SOURCE_DATE_EPOCH" "$out/probe.list" | gzip -9n > "$out/probe-initramfs.cpio.gz"

install -m 0644 "$out/arch/arm/boot/zImage" "$images/zImage"
install -m 0644 "$out/$dtb_name" "$images/$dtb_name"
install -m 0644 "$out/probe-initramfs.cpio.gz" "$images/probe-initramfs.cpio.gz"
sumfiles=(zImage "$dtb_name" probe-initramfs.cpio.gz linux.config sources.env)

# Device profile also ships the two-phase pstore probe, which proves the
# ramoops persistent RAM console survives a warm reset (capture without serial).
if [[ "$profile" == device ]]; then
    "${CROSS_COMPILE}gcc" -static -Os -Wall -Wextra \
        -o "$out/pstore-probe" "$repo/boot/probe/pstore_probe.c"
    "${CROSS_COMPILE}strip" "$out/pstore-probe"
    printf '%s\n' 'dir /dev 0755 0 0' 'nod /dev/console 0600 0 0 c 5 1' \
        'dir /proc 0555 0 0' 'dir /sys 0555 0 0' 'dir /sys/fs 0555 0 0' \
        'dir /sys/fs/pstore 0755 0 0' \
        "file /init $out/pstore-probe 0755 0 0" > "$out/pstore.list"
    "$out/usr/gen_init_cpio" -t "$SOURCE_DATE_EPOCH" "$out/pstore.list" | gzip -9n > "$out/pstore-initramfs.cpio.gz"
    install -m 0644 "$out/pstore-initramfs.cpio.gz" "$images/pstore-initramfs.cpio.gz"
    sumfiles+=(pstore-initramfs.cpio.gz)
fi

# Boot bridge: for the device profile, append the first-boot DTB onto the
# zImage so the self-decompressor (CONFIG_ARM_APPENDED_DTB) finds it. The
# launcher enters this raw blob with no DTB loader. zImage is padded to a
# 4-byte boundary first, as the appended-DTB code requires.
if [[ "$profile" == device ]]; then
    cp "$out/arch/arm/boot/zImage" "$out/zImage.pad"
    truncate -s %4 "$out/zImage.pad"
    cat "$out/zImage.pad" "$out/$dtb_name" > "$out/zImage-dtb"
    install -m 0644 "$out/zImage-dtb" "$images/zImage-dtb"
    sumfiles=(zImage-dtb "${sumfiles[@]}")
fi

cp "$out/.config" "$images/linux.config"
cp "$repo/kernel/sources.env" "$images/sources.env"
(cd "$images" && sha256sum "${sumfiles[@]}" > SHA256SUMS)
echo "Rainier kernel ($profile) outputs in $images"
