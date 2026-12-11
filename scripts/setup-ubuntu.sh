#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
repo=$(cd "$(dirname "$0")/.." && pwd)
source /etc/os-release
if [[ $ID != ubuntu || $VERSION_ID != 24.04 || $(uname -m) != x86_64 ]]; then
    echo "This environment recipe targets Ubuntu 24.04 x86_64." >&2
    exit 1
fi
source "$repo/rootfs/buildroot/sources.env"
if [[ ${1:-} != --user-tools-only ]]; then
    mapfile -t packages < "$repo/rootfs/buildroot/ubuntu-packages.lock"
    for entry in "${packages[@]}"; do
        installed=$(dpkg-query -W -f='${db:Status-Status}=${Version}' "${entry%%=*}" 2>/dev/null) || installed=
        if [[ $installed != "installed=${entry#*=}" ]]; then
            elevate=()
            (( EUID == 0 )) || elevate=(sudo)
            "${elevate[@]}" apt-get update
            "${elevate[@]}" apt-get install -y --no-install-recommends "${packages[@]}"
            break
        fi
    done
fi
cache=${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux
mkdir -p "$cache"
exec 9>"$cache/ghidra.lock"
flock 9
if [[ ! -x "$cache/ghidra_11.4.2_PUBLIC/ghidraRun" ]]; then
    tmp=$(mktemp -d "$cache/ghidra.XXXXXX")
    trap 'rm -rf -- "$tmp"' EXIT
    curl --fail --location --retry 3 --silent --show-error --output "$tmp/$GHIDRA_ASSET" "$GHIDRA_URL/$GHIDRA_ASSET"
    (cd "$tmp" && echo "$GHIDRA_SHA256  $GHIDRA_ASSET" | sha256sum --check - && unzip -q "$GHIDRA_ASSET")
    mv "$tmp/ghidra_11.4.2_PUBLIC" "$cache/"
fi
echo "Ghidra launcher at $cache/ghidra_11.4.2_PUBLIC/ghidraRun"
