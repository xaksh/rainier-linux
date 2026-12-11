#!/usr/bin/env bash
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin LC_ALL=C TZ=UTC
repo=$(cd "$(dirname "$0")/.." && pwd)
source "$repo/rootfs/buildroot/sources.env"
cache=${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux
src="$cache/buildroot-$BUILDROOT_COMMIT"
cfg="$repo/rootfs/buildroot/vexpress_defconfig"
config_id=$(sha256sum < "$cfg" | cut -c1-16)
out="$cache/build-$BUILDROOT_COMMIT-$config_id"
images="$repo/artifacts/qemu"
[[ "$cache" != *[[:space:]]* ]] || { echo "Choose a Linux cache path without spaces using XDG_CACHE_HOME" >&2; exit 1; }
mkdir -p "$cache" "$images"
exec 9>"$cache/build.lock"
flock 9
if [[ ! -d "$src" ]]; then
    temp=$(mktemp -d "$cache/fetch.XXXXXX")
    trap 'rm -rf -- "$temp"' EXIT
    git clone --quiet --depth 1 --branch "$BUILDROOT_TAG" "$BUILDROOT_URL" "$temp"
    [[ $(git -C "$temp" rev-parse HEAD) == "$BUILDROOT_COMMIT" ]]
    mv "$temp" "$src"
    trap - EXIT
fi
[[ $(git -C "$src" rev-parse HEAD) == "$BUILDROOT_COMMIT" ]]
[[ -z $(git -C "$src" status --porcelain --untracked-files=normal) ]]
export SOURCE_DATE_EPOCH=$(git -C "$src" log -1 --format=%ct)
export BR2_DL_DIR="$cache/downloads"
brmake=(make -C "$src" "O=$out")
if [[ ! -f "$out/.config" ]]; then
    mkdir -p "$out"
    cp "$cfg" "$out/rainier_defconfig"
    "${brmake[@]}" "BR2_DEFCONFIG=$out/rainier_defconfig" defconfig
fi
install -m 0755 "$repo/rootfs/buildroot/post-build.sh" "$out/rainier-post-build.sh"
"${brmake[@]}" "BR2_ROOTFS_POST_BUILD_SCRIPT=$out/rainier-post-build.sh" all
for name in zImage vexpress-v2p-ca9.dtb rootfs.cpio.gz; do
    install -m 0644 "$out/images/$name" "$images/$name"
done
sed -e 's|^BR2_DEFCONFIG=.*|BR2_DEFCONFIG="rootfs/buildroot/vexpress_defconfig"|' \
    -e 's|^BR2_ROOTFS_POST_BUILD_SCRIPT=.*|BR2_ROOTFS_POST_BUILD_SCRIPT="rootfs/buildroot/post-build.sh"|' \
    "$out/.config" > "$images/buildroot.config"
cp "$out/build/linux-6.12.27/.config" "$images/linux.config"
"${brmake[@]}" -s --no-print-directory show-info > "$images/packages.json"
cp "$repo/rootfs/buildroot/sources.env" "$images/sources.env"
cp "$repo/rootfs/buildroot/post-build.sh" "$images/post-build.sh"
(cd "$images" && sha256sum zImage vexpress-v2p-ca9.dtb rootfs.cpio.gz buildroot.config linux.config packages.json sources.env post-build.sh > SHA256SUMS)
