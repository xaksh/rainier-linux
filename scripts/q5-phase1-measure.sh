#!/bin/sh
# Rainier Phase-1 power audit measurement script (the tool that produced
# docs/POWER-AUDIT-PHASE1.md, 2026-12-12).
#
# Usage: copy to the Q5 (e.g. /tmp), chmod +x, run detached:
#   setsid /bin/sh /tmp/q5-phase1-measure.sh >>/run/q5-p3-measure.log 2>&1 </dev/null &
#
# It waits for the USB cable to come out (max 20 min), then measures, on
# battery only:
#   A: idle floor (current q5-powerd BAT profile state)
#   B: Wi-Fi delta (wlan0 down 60 s settle + 8 samples; then up + re-DHCP)
#   C: pocket sleep (LCD+KBD 0, and scanout stopped via fb0/blank on kernels
#      with the Phase-3 .fb_blank; on older kernels the blank write no-ops)
#   D: restored baseline
#
# Method: each phase settles, then takes N instantaneous gauge samples
# (raw current_now/voltage_now) so mean/SEM can be computed offline.
# The cable guard re-checks ci_hdrc.0 before/after every phase and aborts
# as INVALID if the cable is reattached — a mid-run reattach silently
# invalidates everything after it (learned the hard way, 2026-12-12).
#
# Do NOT use the keyboard/screen or press the power button while it runs.
# Requires: q5-powerd running (BAT profile), q5-backlight on PATH.

LOG=/run/q5-p3-measure.log
BAT=/sys/class/power_supply/max170xx_battery
UDC=/sys/class/udc/ci_hdrc.0/state

ts() { date '+%H:%M:%S'; }
log() { echo "[$(ts)] $*" >> "$LOG"; }

: > "$LOG"
log "p3-measure started (pid $$)"

# ---- Phase 0: wait for unplug (max 20 min) ----
i=0
while [ "$(cat $UDC 2>/dev/null)" != "not attached" ]; do
    sleep 5
    i=$((i+1))
    if [ $i -gt 240 ]; then
        log "TIMEOUT: USB still attached after 20 min; aborting"
        exit 1
    fi
done
log "USB detached; power-mode=$(cat /run/q5-power-mode 2>/dev/null)"

# ---- guard: bail out if the cable comes back ----
check_battery() {
    if [ "$(cat $UDC 2>/dev/null)" != "not attached" ]; then
        log "INVALID: USB reattached during [$1]; aborting (q5-powerd will restore the AC profile)"
        rm -f /run/q5-screen-off /run/q5-asleep
        exit 1
    fi
}

sample_phase() {
    # $1=label  $2=settle seconds  $3=n samples  $4=interval seconds
    check_battery "$1"
    log "== $1: settling ${2}s then ${3} samples x ${4}s =="
    sleep "$2"
    i=0
    while [ $i -lt "$3" ]; do
        echo "SAMPLE $1 $(cat $BAT/current_now 2>/dev/null) $(cat $BAT/voltage_now 2>/dev/null)" >> "$LOG"
        i=$((i+1))
        if [ $i -lt "$3" ]; then
            sleep "$4"
        fi
    done
    check_battery "$1"
    log "== $1: done =="
}

# ---- A: floor characterization ----
sample_phase "A-FLOOR" 30 8 10

# ---- B: Wi-Fi delta ----
log "wlan0 DOWN for the B phase"
ip link set wlan0 down
sample_phase "B-WLAN-DOWN" 60 8 10
log "wlan0 UP"
ip link set wlan0 up
i=0
while ! ip addr show wlan0 2>/dev/null | grep -q 'inet '; do
    sleep 2
    i=$((i+1))
    if [ $i -gt 45 ]; then
        log "WARNING: wlan0 has no address after 90s of polling"
        break
    fi
done
log "wlan0 addressed again after ~$((i*2))s of polling"
sample_phase "B-WLAN-UP" 90 6 10

# ---- C: pocket sleep (backlight off + scanout stopped) ----
check_battery "C"
RAW=$(/usr/local/bin/q5-backlight 2>/dev/null | sed -n 's/^LCD raw: \([0-9]*\).*/\1/p')
log "C: LCD raw saved=$RAW; LCD+KBD -> 0, scanout stopped"
touch /run/q5-screen-off /run/q5-asleep
/usr/local/bin/q5-backlight off
if [ -e /sys/class/graphics/fb0/blank ]; then
    echo 1 > /sys/class/graphics/fb0/blank
fi
sample_phase "C-SLEEP-BLK0" 60 8 10
rm -f /run/q5-screen-off /run/q5-asleep
if [ -e /sys/class/graphics/fb0/blank ]; then
    echo 0 > /sys/class/graphics/fb0/blank
fi
if [ -n "$RAW" ]; then
    /usr/local/bin/q5-backlight lcd-raw "$RAW"
fi
sample_phase "D-RESTORED" 60 4 10

log "== DONE =="