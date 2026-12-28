#!/usr/bin/env bash
# Put the kernel that build-sysadmin-kernel.sh made on the Q5 and restart into
# it from the running Linux, without BB10 (q5-kexec). The phone must already
# run a kernel with CONFIG_KEXEC. Run it in WSL, from the repo:
#
#   bash scripts/kexec-q5.sh              copy the kernel and modules, restart
#   bash scripts/kexec-q5.sh --append "x=y"     (all options go to q5-kexec)
#
# The old modules stay on the phone in /lib/modules/<version>.previous. Modules
# that only the old folder has are named, they are not copied.
# Set Q5=root@ADDRESS if the phone is not found by itself.
set -euo pipefail
export LC_ALL=C
REPO=$(cd "$(dirname "$0")/.." && pwd)
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux"
OUT="$CACHE/rainier-kernel-7.3.8"
VER=7.3.8
GIVEN=${Q5:-}
Q5=${GIVEN:-root@172.16.42.1}
# Windows' ssh has the key and the USB network. The alias makes it check the
# phone's own host key whatever address is used.
q5() { ssh.exe -o ConnectTimeout=5 -o BatchMode=yes -o HostKeyAlias=172.16.42.1 "$Q5" "$@"; }
# Windows sometimes gives its side of the USB network no 172.16.42.x address.
# The phone then still answers on its IPv6 link-local one, new at each start.
find_q5() {
    local a
    [[ -n "$GIVEN" ]] && return 0
    for a in 172.16.42.1 $(powershell.exe -NoProfile -Command '
        Get-NetAdapter | Where-Object { $_.Status -eq "Up" -and $_.InterfaceDescription -like "*Ncm*" } | ForEach-Object {
            $i = $_.ifIndex; ping.exe -6 -n 1 -w 500 "ff02::1%$i" | Out-Null
            Get-NetNeighbor -InterfaceIndex $i -AddressFamily IPv6 -ErrorAction SilentlyContinue |
                Where-Object { $_.IPAddress -like "fe80::*" -and $_.LinkLayerAddress -notlike "00-00-00*" } |
                ForEach-Object { ($_.IPAddress -replace "%.*") + "%$i" } }' </dev/null 2>/dev/null | tr -d '\r'); do
        Q5=root@$a
        q5 true </dev/null 2>/dev/null && return 0
    done
    return 1
}

[[ -f "$OUT/zImage-dtb" && -d "$OUT/modroot/lib/modules/$VER" ]] || { echo "build first: scripts/build-sysadmin-kernel.sh" >&2; exit 1; }
find_q5 || { echo "the Q5 does not answer; is it running Linux?" >&2; exit 1; }
old=$(q5 cat /proc/sys/kernel/random/boot_id </dev/null | tr -d '\r')
[[ -n "$old" ]] || { echo "the Q5 does not answer; is it running Linux?" >&2; exit 1; }
q5 "test -e /sys/kernel/kexec_loaded" </dev/null || { echo "the running kernel has no kexec: start this one through BB10 (fire-q5-handoff.sh)" >&2; exit 1; }

# Modules carry symbol checksums (CONFIG_MODVERSIONS): old ones do not load.
cd "$OUT/modroot/lib/modules"
sum=$(find "$VER" -name '*.ko' -print0 | sort -z | xargs -0 sha256sum | sha256sum | cut -c1-64)
if [[ "$(q5 cat /lib/modules/$VER/.kexec-q5 </dev/null 2>/dev/null | tr -d '\r')" != "$sum" ]]; then
    echo "copying modules"
    tar cz --exclude=build --exclude=source "$VER" | q5 "set -e; cd /lib/modules; rm -rf new; mkdir new; tar xz --no-same-owner -C new; echo $sum > new/$VER/.kexec-q5
        find $VER -name '*.ko' | sed 's|.*/||' | sort > /run/ko.old; find new -name '*.ko' | sed 's|.*/||' | sort > /run/ko.new
        comm -23 /run/ko.old /run/ko.new | sed 's/^/not in this build, only in $VER.previous: /'; rm -f /run/ko.old /run/ko.new
        rm -rf $VER.previous; mv $VER $VER.previous; mv new/$VER $VER; rmdir new; sync"
fi
echo "copying the kernel"
q5 "cat > /root/zImage-dtb.kexec && sync" < "$OUT/zImage-dtb"

start=$SECONDS
args=$(printf ' %q' "$@")
q5 "q5-kexec /root/zImage-dtb.kexec${args% \'\'}" </dev/null
while (( SECONDS - start < 180 )); do
    find_q5 || { sleep 1; continue; }
    new=$(q5 cat /proc/sys/kernel/random/boot_id </dev/null 2>/dev/null | tr -d '\r' || true)
    if [[ -n "$new" && "$new" != "$old" ]]; then
        echo "$Q5"
        echo "up again after $((SECONDS - start)) s: $(q5 uname -v </dev/null | tr -d '\r')"
        exit 0
    fi
    sleep 1
done
echo "the Q5 is not back. A hang resets it to BB10 within 8 minutes; then see ramoops before the next start." >&2
exit 1
