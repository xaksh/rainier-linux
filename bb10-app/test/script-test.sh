#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Runs start-linux.sh against stand-ins for BB10's tools. No phone involved.
# BB10's shell is a pdksh, so this runs with two relatives of it, loksh and mksh,
# in a small container (needs Docker, and the network the first time).
set -uo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
if [ -z "${KSH:-}" ]; then
    docker image inspect rainier-ksh-test > /dev/null 2>&1 ||
        printf 'FROM alpine:3.20\nRUN apk add --no-cache bash coreutils loksh mksh\n' | docker build -q -t rainier-ksh-test - > /dev/null || exit 1
    pids=()
    for k in ksh mksh; do
        docker run --rm --network none -e KSH=$k -v "$HERE:/a:ro" rainier-ksh-test \
            bash -c "tr -d '\r' < /a/test/script-test.sh > /tmp/t.sh; HERE=/a; sed -i 's#^HERE=.*#HERE=/a#' /tmp/t.sh; bash /tmp/t.sh" & pids+=($!)
    done
    rc=0; for p in "${pids[@]}"; do wait "$p" || rc=1; done
    exit $rc
fi
R="$(mktemp -d)"; trap 'rm -rf "$R"' EXIT
sed 's/\r$//' "$HERE/start-linux.sh" > "$R/s.sh"
bad=0
ok() { if [ "$1" = 0 ]; then echo "  PASS $2"; else echo "  FAIL $2"; sed 's/^/      /' "$R/out"; bad=$((bad+1)); fi; }

setup() {
    rm -rf "$R/f"; mkdir -p "$R/f"/{app,card/linux,diag,bin,state}
    F="$R/f"; echo kernel > "$F/card/linux/rainier-boot.bundle"; : > "$F/sd0"
    cat > "$F/bin/ls" <<X
#!/bin/sh
# everything belongs to root here, unless the test says otherwise
echo "drwx------ 2 \$(cat $F/state/uid 2>/dev/null || echo 0) 0 0 x"
X
    # a file may only run after pathtrust has seen it
    cat > "$F/bin/pathtrust" <<X
#!/bin/sh
echo "\${1#!}" >> $F/state/trusted
X
    printf '#!/bin/sh\necho "${BOARD:-MSM8960_V3.2.1.1_F_R094_Rev:14}"\n' > "$F/bin/uname"
    mkdir -p "$F/root/lib/firmware/bcm" "$F/root/lib/firmware/bluetooth" "$F/root/var/wlan" "$F/root/base/lib"
    echo fw > "$F/root/lib/firmware/bcm/firmware_bcm4334.bin"
    echo hspa > "$F/root/lib/firmware/bcm/hspa.ini"; ln -s ../../lib/firmware/bcm/hspa.ini "$F/root/var/wlan/bcm_cfg.ini"
    echo bt > "$F/root/lib/firmware/bluetooth/BCM_BCM4334_R044_Nevada.hcd"
    echo cam > "$F/root/base/lib/libOsprey_VB6955_5M_Bayer.so"
    for t in pmem-object tzwdt-state handoff-loader; do
        cat > "$F/app/$t" <<X
#!/bin/sh
grep -qxF "\$0" $F/state/trusted || { echo "untrusted \$0" >> $F/state/bad; exit 126; }
echo "$t \$*" >> $F/state/calls
. $F/state/$t
X
    done
    echo 'echo "PMEM RESULT rc=0 RESERVED"' > "$F/state/pmem-object"
    echo 'echo "LOADER RESULT rc=0 OK"; exit 0' > "$F/state/handoff-loader"
    export_seq "UNVERIFIED 3.2" "UNVERIFIED 0.1" "MATCH 479.0"
    printf '#!/bin/sh\necho s >> %s/state/sleeps; exec /bin/sleep 0.2\n' "$F" > "$F/bin/sleep"
    chmod +x "$F"/app/* "$F"/bin/*
}
export_seq() { # one "TOKEN left" per export; the last one repeats
    printf '%s\n' "$@" > "$F/state/seq"
    cat > "$F/state/tzwdt-state" <<X
n=\$(cat $F/state/n 2>/dev/null || echo 0); n=\$((n+1)); echo \$n > $F/state/n
l=\$(sed -n "\${n}p" $F/state/seq); [ -n "\$l" ] || l=\$(tail -1 $F/state/seq)
echo state > "\$2"
echo "TZWDT export file=\$2 counter=0x1 left_s=\${l#* }"
echo "TZWDT RESULT rc=0 EXPORTED token=\${l% *}"
X
}
feed() { # what the app sends: the script, the start line, and the answer once READY is there
    cat "$R/s.sh"; echo "q5_main $1 '$F/app'"
    for _ in $(seq 100); do
        grep -q '^Q5|\(READY\|FAIL\|CHECKED\)' "$R/out" && break
        sleep 0.1
    done
    [ -z "$2" ] || echo "$2"
}
shell() {
    env Q5_ROOT="$F/root" Q5_BIN="$F/bin" Q5_DIR="$F/diag/rainier-" Q5_CARD="$F/card" Q5_SD="$F/sd0" Q5_PT="$F/bin/pathtrust" \
        Q5_SLEEP="$F/bin/sleep" timeout 40 "$KSH"
}
run() { : > "$R/out"; feed "$1" "${2:-}" 2>/dev/null | shell > "$R/out" 2>&1; }   # mode, answer to READY
has() { grep -qF -- "$1" "$R/out"; }

setup; run check
{ has 'Q5|CHECKED' && has 'Q5|LEFT|3' && ! has 'Q5|FIRE' && ! grep -v -- --check "$F/state/calls" | grep -q '^handoff-loader'; }; ok $? "check waits for the pet, passes, and never calls the loader for real"
[ ! -e "$F/state/bad" ]; ok $? "every tool is registered before its first start"
[ -s "$F/card/linux/last-start.log" ]; ok $? "a log is left on the card"
[ -z "$(ls -A "$F/diag")" ]; ok $? "and nothing in RAM"
! grep -v "^#" "$R/s.sh" | grep -v "q5_own_file wifi.txt /var/wlan/bcm_cfg.ini" | grep -qE "/tmp|/var|mkdir"; ok $? "no folder on the internal storage is used"

[ "$(cd "$F/card/linux"; cat bb10-wifi.bin bb10-wifi.txt bb10-bluetooth.hcd bb10-camera.so | tr '\n' ' ')" = "fw hspa bt cam " ]; ok $? "the phone's own files are on the card, with the settings BB10 chose"
run check; { ! has 'copied' && ! has 'WARN'; }; ok $? "and are not copied again"
setup; export_seq "MATCH 400.0"; rm -r "$F/root"; run check
{ has 'WARN BB10 has no wifi.bin' && has 'Q5|CHECKED'; }; ok $? "missing files do not stop the start"
setup; BOARD=MSM8960_V3.2.1.1_F_R085_Rev:09 run go fire
{ has 'Q5|FAIL|This phone is not a Q5 SQR100-3' && [ ! -e "$F/state/calls" ] && [ ! -e "$F/card/linux/bb10-wifi.bin" ]; }; ok $? "another model is refused before anything happens"

setup; export_seq "MATCH 400.0"; run go fire
{ has 'Q5|FIRE' && grep '^handoff-loader' "$F/state/calls" | tail -1 | grep -q -- "--min-left-s 60" && [ "$(grep '^handoff-loader' "$F/state/calls" | grep -vc -- --check)" = 1 ]; }; ok $? "go fires once, after the word fire"
grep '^handoff-loader' "$F/state/calls" | grep -v -- --check | grep -q -- "--pmem-base 0xbfefb000 --park-base 0xbff7b000 --tzwdt-state $F/diag/rainier-tzwdt.state"; ok $? "with the addresses of fire-q5-handoff.sh"

setup; export_seq "MATCH 400.0"; run go stop
{ ! has 'Q5|FIRE' && ! grep '^handoff-loader' "$F/state/calls" | grep -qv -- --check; }; ok $? "any other word stops"
setup; export_seq "MATCH 400.0"; run go
{ has 'Q5|READY' && ! has 'Q5|FIRE' && ! grep '^handoff-loader' "$F/state/calls" | grep -qv -- --check; }; ok $? "a closed pipe instead of an answer stops"

setup; export_seq "MATCH 2.0" "MATCH 470.0"; run check
{ has 'Q5|LEFT|2' && has 'Q5|CHECKED'; }; ok $? "a confirmed state too close to the next pet is not used"
setup; export_seq "UNVERIFIED 1.0"; run check
{ has 'did not line up' && ! grep -q '^handoff-loader' "$F/state/calls"; }; ok $? "never confirmed: gives up, loader not called"
setup; echo 'echo "TZWDT timer left_s=300.0"; echo "TZWDT RESULT rc=2 WRITE-FAILED"; exit 2' > "$F/state/tzwdt-state"; run check
{ has "Could not read BB10's watchdog: rc=2 WRITE-FAILED" && ! has 'Q5|LEFT'; }; ok $? "a failing watchdog tool is reported at once, not waited for"
setup; echo 'echo "sh: tzwdt-state: Operation not permitted"; exit 126' > "$F/state/tzwdt-state"; run check
{ has "Restart the phone and try again" && ! has 'Q5|LEFT'; }; ok $? "a blocked tool asks for a restart"
setup; rm "$F/card/linux/rainier-boot.bundle"; run go fire
{ has 'Q5|FAIL|The card has no Linux kernel' && [ ! -e "$F/state/calls" ]; }; ok $? "no kernel on the card"
setup; echo 100 > "$F/state/uid"; run go fire
{ has 'Q5|FAIL|No root access' && [ ! -e "$F/state/calls" ]; }; ok $? "no root"
setup; echo 'echo "PMEM RESULT rc=3 REFUSED"; exit 3' > "$F/state/pmem-object"; run go fire
{ has 'Q5|FAIL|Could not reserve memory' && ! grep -q '^handoff-loader' "$F/state/calls"; }; ok $? "reservation refused"
setup; export_seq "MATCH 400.0"; echo 'echo "LOADER RESULT rc=3 REFUSED-BLOB-HEADER"; exit 3' > "$F/state/handoff-loader"; run go fire
{ has 'Q5|FAIL|The start check failed: REFUSED-BLOB-HEADER' && ! has 'Q5|READY'; }; ok $? "a bad kernel is refused before READY"
setup; export_seq "MATCH 400.0"; echo 'case "$*" in *--check*) echo "LOADER RESULT rc=0 OK"; exit 0;; esac; echo "LOADER RESULT rc=3 REFUSED-TZ-COUNTER"; exit 3' > "$F/state/handoff-loader"; run go fire
has 'Q5|FAIL|Linux did not start: REFUSED-TZ-COUNTER'; ok $? "a refusal at the start itself is reported"
setup; export_seq "UNVERIFIED 300.0"; : > "$R/out"
feed go fire 2>/dev/null | shell 2>/dev/null | sed '/LEFT/q' > "$R/seen"   # the app closes its end after the first LEFT
sleep 1; a=$(wc -l < "$F/state/sleeps"); sleep 1
{ grep -q LEFT "$R/seen" && [ "$a" = "$(wc -l < "$F/state/sleeps")" ] && ! grep -q '^handoff-loader' "$F/state/calls"; }; ok $? "cancel (closed output) ends the script during the wait"
[ -z "$(ls -A "$F/diag")" ]; ok $? "and the RAM is freed"
echo "script-test bad=$bad ($KSH)"
[ "$bad" = 0 ]
