#!/usr/bin/env bash
#
# fire-q5-handoff.sh — one-command Q5 (rainier) handoff: BB10 -> mainline Linux.
#
# Replaces the manual, per-step sequence with a fixed, repeatable procedure:
#
#   1. stage      scp the boot bundle to RAM (/dev/shmem) and pathtrust the three
#                 BB10 tools before first execution. The tools are those of the
#                 installed Start Linux app (scripts/install-bb10-app.sh app).
#   2. reserve    pmem-object reserve bb2droid_trace / bb2droid_park.
#   3. export     tzwdt-state export, re-running until bide's stock pet lands
#                 token=MATCH (waiting left_s+5 s per try when UNVERIFIED).
#   4. tap        pause for the operator to tap the Power button (the panel /
#                 LM3585 / SDCC3 rails must be active at the jump).
#   5. fire       the chained SD-read + fresh export + handoff-loader one-liner.
#
# Device access goes through the *Windows* OpenSSH client (ssh.exe,
# the `bbq5` host alias in %USERPROFILE%\.ssh\config) invoked from WSL, because
# WSL's own ssh config does not define bbq5.
#
# Usage (from the repo root, in an interactive terminal):
#   wsl -d Ubuntu-24.04 -e bash -lc "cd '$(pwd)' && bash scripts/fire-q5-handoff.sh"
#
set -uo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BB10="$REPO/artifacts/rainier-sysadmin/bb10"
# On the handset. Data goes to /dev/shmem (RAM). Not /tmp: a folder below it lands on
# the internal eMMC (docs/BB10-APP.md). BB10 runs no programs from /dev/shmem.
APP=/apps/org.rainierlinux.startlinux.testDev__startlinuxc0c444c4/native
STAGE=/dev/shmem/rainier-          # start of the file names; tzwdt-state accepts no other
PMEM_BASE=0xbfefb000               # bb2droid_trace
PARK_BASE=0xbff7b000               # bb2droid_park
MIN_LEFT_S=60

ssh_bb()  { ssh.exe -o ConnectTimeout=10 bbq5 "$@"; }
step()    { printf '\n=== %s ===\n' "$*"; }
die()     { echo "ERROR: $*" >&2; exit 1; }

# ---------------------------------------------------------------- 0. prereqs
step "prerequisites"
command -v ssh.exe  >/dev/null 2>&1 || die "ssh.exe not found (Windows OpenSSH must be on the WSL PATH)"
[[ -f "$BB10/rainier-boot.bundle" ]] || die "missing bundle: $BB10/rainier-boot.bundle"
ssh_bb 'echo ok' >/dev/null 2>&1 || die "handset not reachable via ssh bbq5 (is it on BB10 and awake?)"
for t in pmem-object tzwdt-state handoff-loader; do
    here="$(cksum < "$BB10/$t")" || die "missing tool: $BB10/$t"
    [[ "$(ssh_bb "cksum < $APP/$t" 2>/dev/null </dev/null | tr -d '\r' | awk '{print $1,$2}')" == "$(awk '{print $1,$2}' <<<"$here")" ]] \
        || die "$t in the Start Linux app is missing or not this build: run build-bb10-app.sh and install-bb10-app.sh app"
done
echo "bundle present; handset reachable; tools installed"

# ------------------------------------------------------------------ 1. stage
step "stage bundle, trust tools"
ssh_bb "/proc/boot/pathtrust '!$APP/pmem-object' \
        && /proc/boot/pathtrust '!$APP/tzwdt-state' \
        && /proc/boot/pathtrust '!$APP/handoff-loader'"             || die "pathtrust failed"
ssh_bb "cat > ${STAGE}boot.bundle" < "$BB10/rainier-boot.bundle"    || die "copying the bundle failed"
[[ "$(ssh_bb "cksum < ${STAGE}boot.bundle" </dev/null | tr -d '\r' | awk '{print $1,$2}')" \
   == "$(cksum < "$BB10/rainier-boot.bundle" | awk '{print $1,$2}')" ]] || die "the bundle copy differs"
echo "staged to ${STAGE}boot.bundle (RAM)"

# ---------------------------------------------------------------- 2. reserve
step "reserve preserved memory"
res="$(ssh_bb "$APP/pmem-object reserve bb2droid_trace 80000 \
               && $APP/pmem-object reserve bb2droid_park 1000" 2>&1)"
printf '%s\n' "$res" | grep -E 'PMEM RESULT' || true
# Fresh reserve -> "rc=0 RESERVED"; already-reserved -> "rc=0 RESERVE-EXISTING".
# Both are rc=0 success, so key the check on "PMEM RESULT rc=0", not the suffix.
n="$(printf '%s\n' "$res" | grep -c 'PMEM RESULT rc=0')"
[[ "$n" -eq 2 ]] || die "reserve did not report rc=0 twice (got $n)"
echo "reserved bb2droid_trace + bb2droid_park"

# --------------------------------------------------- 3. export until MATCH
step "export TZ watchdog state (waiting for bide's pet until MATCH)"
attempt=0
while true; do
    attempt=$((attempt+1))
    out="$(ssh_bb "$APP/tzwdt-state export ${STAGE}tzwdt.state" 2>&1)"
    token="$(printf '%s\n' "$out" | grep -o 'token=[A-Z]*' | tail -1 | cut -d= -f2)"
    left_s="$(printf '%s\n' "$out" | grep -o 'left_s=[0-9.]*' | tail -1 | cut -d= -f2)"
    echo "  attempt $attempt: token=${token:-?} left_s=${left_s:-?}"
    [[ "$token" == "MATCH" ]] && break
    [[ -n "$left_s" ]] || { printf '%s\n' "$out"; die "could not parse token/left_s from export"; }
    wait_s="$(awk "BEGIN{printf \"%d\", $left_s + 5}")"
    echo "  token=UNVERIFIED — next pet in ~${left_s}s; sleeping ${wait_s}s then re-exporting"
    sleep "$wait_s"
done
echo "token=MATCH — state is fireable"

# ------------------------------------------------------------- 4. power tap
step "READY TO FIRE"
echo "The TZ state is MATCH. If the screen slept during the wait, wake it now."
if [[ -t 0 ]]; then
    echo ">>> TAP THE POWER BUTTON, then press Enter to fire. <<<"
    read -r _
else
    echo ">>> TAP THE POWER BUTTON NOW — firing in ${TAP_WAIT_S:-12} s (non-interactive). <<<"
    sleep "${TAP_WAIT_S:-12}"
fi

# ------------------------------------------------------------------ 5. fire
step "fire"
ssh_bb "(dd if=/dev/emmc/sd0 of=/dev/null bs=65536 count=4096 >/dev/null 2>&1 &) \
        && sleep 1 \
        && $APP/tzwdt-state export ${STAGE}tzwdt.state \
        && $APP/handoff-loader handoff --min-left-s $MIN_LEFT_S \
             --blob ${STAGE}boot.bundle \
             --pmem-base $PMEM_BASE --park-base $PARK_BASE \
             --tzwdt-state ${STAGE}tzwdt.state"
fire_rc=$?
echo
echo "(ssh exit $fire_rc — 'Connection reset' / 255 after 't1 READY' is the success signature)"

step "next"
echo "Wait ~15-20 s, then verify Linux came up:"
echo "  ssh root@172.16.42.1 \"uname -a; nproc; dmesg | grep -iE 'wcd|slim'\""