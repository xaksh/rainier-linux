#!/usr/bin/env bash
# Make the Rainier kernel tree from this repository alone:
#   pinned Linux tarball (kernel/sources.env, SHA-256 checked)
#   + kernel/patches/series-7.3.8 in order
#   + every Rainier source in kernel/ at its place in the tree.
# Host-only. Prints the tree's path on the last line.
#
# The tree is managed: a changed patch series makes a fresh one, and a changed
# source is copied over. Do not edit it by hand: edits belong in kernel/.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin LC_ALL=C

REPO=$(cd "$(dirname "$0")/.." && pwd)
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux"
eval "$(tr -d '\r' < "$REPO/kernel/sources.env")"
SERIES="$REPO/kernel/patches/series-$LINUX_VERSION"
TREE="$CACHE/linux-$LINUX_VERSION-rainier"
TARBALL="$CACHE/downloads/linux-$LINUX_VERSION.tar.xz"
STAMP="$TREE/.rainier-stamp"
log() { echo "$*" >&2; }

mapfile -t PATCHES < <(tr -d '\r' < "$SERIES/series" | grep -v '^\s*\(#\|$\)')
want=$({ echo "$LINUX_SHA256"; for p in "${PATCHES[@]}"; do tr -d '\r' < "$SERIES/$p"; done; } | sha256sum | cut -d' ' -f1)

if [[ "$(cat "$STAMP" 2>/dev/null || true)" != "$want" ]]; then
    if [[ ! -f "$TARBALL" ]]; then
        log "downloading $LINUX_URL"
        mkdir -p "$CACHE/downloads"
        curl -fL -o "$TARBALL.part" "$LINUX_URL"
        mv "$TARBALL.part" "$TARBALL"
    fi
    echo "$LINUX_SHA256  $TARBALL" | sha256sum -c --quiet - >&2
    log "making a fresh tree: $TREE"
    rm -rf "$TREE" "$TREE.new"
    mkdir -p "$TREE.new"
    tar -xf "$TARBALL" -C "$TREE.new" --strip-components=1
    for p in "${PATCHES[@]}"; do
        log "applying $p"
        # -F0: a patch that no longer fits exactly must fail, not guess.
        tr -d '\r' < "$SERIES/$p" | patch -d "$TREE.new" -p1 -N -s -F0 >&2
    done
    echo "$want" > "$TREE.new/.rainier-stamp"
    mv "$TREE.new" "$TREE"
fi

# Copy a source (CRs stripped) only when it changed, so make rebuilds only that.
put() {
    local src="$REPO/kernel/$1" dst="$TREE/$2/$1" tmp
    tmp=$(mktemp "$CACHE/put.XXXXXX")
    tr -d '\r' < "$src" > "$tmp"
    if cmp -s "$tmp" "$dst"; then rm -f "$tmp"; else chmod 0644 "$tmp"; mv "$tmp" "$dst"; log "updated $2/$1"; fi
}

put rainier-slim.h include/linux
put rainier_slim_ctrl.c drivers/slimbus
put rainier_wcd9310.c sound/soc/codecs
put msm-pcm-routing.h arch/arm/mach-qcom
for f in "$REPO"/kernel/rainier_*.[chS]; do
    n=$(basename "$f")
    case "$n" in
        rainier_slim_ctrl.c|rainier_wcd9310.c) ;;
        *) put "$n" arch/arm/mach-qcom ;;
    esac
done

echo "$TREE"
