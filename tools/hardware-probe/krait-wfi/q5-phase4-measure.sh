#!/bin/sh
# SPDX-License-Identifier: MIT
# Rainier Phase 4 power measurement (Boot #33, Krait WFI fix in kernel).
# Same method as scripts/q5-phase1-measure.sh so the numbers compare with
# docs/POWER-AUDIT-PHASE1.md (A-FLOOR 1,211.3 mW, B-WLAN-DOWN 1,032.7 mW,
# both measured with WFI-as-NOP):
#   setsid /bin/sh /root/q5-phase4-measure.sh </dev/null >/dev/null 2>&1 &
# Waits (max 20 min) for the USB cable to come out, then:
#   A: active idle, Wi-Fi up       (30 s settle, 30 samples x 2 s)
#   B: wlan0 down                  (60 s settle, 30 samples x 2 s)
# Aborts as INVALID if the cable comes back. Results go to $LOG.
LOG=/root/q5-phase4-measure.log
BAT=/sys/class/power_supply/max170xx_battery
UDC=/sys/class/udc/ci_hdrc.0/state
log() { echo "[$(date '+%H:%M:%S')] $*" >> "$LOG"; }
: > "$LOG"
log "phase4-measure started (pid $$)"
i=0
while [ "$(cat $UDC 2>/dev/null)" != "not attached" ]; do
	sleep 5; i=$((i + 1))
	[ $i -gt 240 ] && { log "TIMEOUT: USB still attached"; exit 1; }
done
log "USB detached; power-mode=$(cat /run/q5-power-mode 2>/dev/null) gov=$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_governor)"
guard() { [ "$(cat $UDC 2>/dev/null)" != "not attached" ] && { log "INVALID: USB reattached during [$1]"; ip link set wlan0 up; exit 1; }; }
phase() {
	guard "$1"; log "== $1: settle ${2}s, 30 x 2 s =="; sleep "$2"
	n=0
	while [ $n -lt 30 ]; do
		echo "SAMPLE $1 $(cat $BAT/current_now) $(cat $BAT/voltage_now)" >> "$LOG"
		n=$((n + 1)); sleep 2
	done
	for c in 0 1; do log "$1 cpu$c state0 usage=$(cat /sys/devices/system/cpu/cpu$c/cpuidle/state0/usage) time=$(cat /sys/devices/system/cpu/cpu$c/cpuidle/state0/time)"; done
	guard "$1"; log "== $1: done =="
}
phase A-FLOOR 30
ip link set wlan0 down
phase B-WLAN-DOWN 60
ip link set wlan0 up
log "DONE (wlan0 back up; replug USB)"
