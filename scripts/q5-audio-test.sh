#!/usr/bin/env bash
# One-boot speaker test: run it once after Linux is up on the Q5.  It plays
# short tones (quiet first), collects everything needed to explain a silent or
# failed run, and saves it all on this computer.
# SPDX-License-Identifier: MIT
#
#   wsl -d Ubuntu-24.04 -e bash -lc "cd '<repo>' && bash scripts/q5-audio-test.sh"
#
# Env: Q5=root@172.16.42.1   SSH / SCP = client programs (default: Windows
# ssh.exe / scp.exe when present, as fire-q5-handoff.sh uses).
#
# Safe on the handset: reads dmesg, /proc and the ASoC debugfs files only.  It
# never opens debugfs/regmap (AGENTS.md rule 5) and writes nothing but
# /root/q5-tone.py, files under /tmp and the sound card's mixer controls.  The
# kernel caps the speaker levels (LINEOUT 8, RX5 digital 84 = 0 dB).
set -uo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
Q5="${Q5:-root@172.16.42.1}"
if command -v ssh.exe >/dev/null 2>&1; then : "${SSH:=ssh.exe}" "${SCP:=scp.exe}"; fi
: "${SSH:=ssh}" "${SCP:=scp}"
native() { if [[ "$SCP" == *.exe ]] && command -v wslpath >/dev/null 2>&1; then wslpath -w "$1"; else printf '%s' "$1"; fi; }

DEST="$REPO/artifacts/rainier-sysadmin/audio-test-$(date +%Y%m%d-%H%M%S)"
"$SSH" -o ConnectTimeout=10 "$Q5" true </dev/null || { echo "ERROR: $Q5 does not answer (is Linux up on the Q5?)" >&2; exit 1; }
mkdir -p "$DEST"
"$SCP" -q "$(native "$REPO/scripts/q5-tone.py")" "$Q5:/root/q5-tone.py" || exit 1

"$SSH" "$Q5" 'tr -d "\r" > /tmp/q5-audio-test-run.sh && bash /tmp/q5-audio-test-run.sh' <<'REMOTE' | tee "$DEST/console.txt"
W=/tmp/q5-audio-test; rm -rf "$W"; mkdir -p "$W"; cd "$W" || exit 1
uname -a > system.txt; cat /proc/cmdline >> system.txt; uptime >> system.txt
dmesg > dmesg-boot.txt
cp /proc/asound/cards cards.txt 2>/dev/null
cp /proc/interrupts irq-before.txt
if ! grep -q rainier cards.txt 2>/dev/null; then
    echo "RESULT: NO SOUND CARD - no tones played"
    dmesg | grep -iE 'wcd|slim|apr|q6|adsp|asoc|rainier-card' | tail -40
    tar -C /tmp -czf /tmp/q5-audio-test.tgz q5-audio-test; exit 0
fi
[ -d /sys/kernel/debug/asoc ] || mount -t debugfs none /sys/kernel/debug 2>/dev/null

snap() {  # state while a tone is playing
    {
        cat /proc/asound/card0/pcm0p/sub0/status /proc/asound/card0/pcm0p/sub0/hw_params
        find /sys/kernel/debug/asoc -path '*dapm*' -type f 2>/dev/null | while read -r f; do
            echo "## $f"; cat "$f"
        done
    } > "$1" 2>&1
}
tone() {  # name lineout seconds freq digital
    echo "--- $1: lineout $2, digital $5"
    echo "q5-audio-test: $1" > /dev/kmsg
    # INT, not TERM, so q5-tone.py puts the levels back
    timeout -s INT -k 10 45 python3 -u /root/q5-tone.py "$2" "$3" "$4" "$5" > "$1.txt" 2>&1 &
    p=$!; sleep 2; snap "$1-state.txt"; wait "$p"; rc=$?
    echo "exit $rc" >> "$1.txt"; tail -4 "$1.txt"
    [ "$rc" = 0 ] || failed="$failed $1"
    return "$rc"
}
failed=
if tone tone1-quiet 2 4 1000 54 && tone tone2-medium 4 4 1000 64; then
    tone tone3-normal 6 4 1000 74
    # does the path close and open again cleanly?
    for i in 1 2 3; do tone "reopen$i" 4 3 600 64 || break; done
fi
cp /proc/interrupts irq-after.txt
dmesg > dmesg-after.txt
echo; echo "=== kernel lines since the first tone ==="
sed -n '/q5-audio-test: tone1/,$p' dmesg-after.txt | grep -vE 'pump: |sat: ' | tail -60
echo
if sed -n "/q5-audio-test: tone1/,\$p" dmesg-after.txt | grep -qE "Oops|BUG:|WARNING:|Internal error"; then echo "RESULT: KERNEL WARNING OR OOPS during the tones"; fi
if [ -n "$failed" ]; then echo "RESULT: FAILED:$failed"; else echo "RESULT: every stream completed (whether it was audible is for a person to say)"; fi
tar -C /tmp -czf /tmp/q5-audio-test.tgz q5-audio-test
REMOTE

"$SCP" -q "$Q5:/tmp/q5-audio-test.tgz" "$(native "$DEST")" \
    && tar -C "$DEST" -xzf "$DEST/q5-audio-test.tgz" && echo "saved to $DEST" \
    || echo "WARNING: results are still on the handset in /tmp/q5-audio-test" >&2
