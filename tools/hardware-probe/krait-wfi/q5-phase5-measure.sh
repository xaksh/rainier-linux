#!/bin/sh
# SPDX-License-Identifier: MIT
# Rainier Boot #35 power measurement (same method as q5-phase4b-measure.sh).
#   setsid /bin/sh /root/q5-phase5-measure.sh </dev/null >/dev/null 2>&1 &
# Waits (max 20 min) for USB unplug, lets q5-powerd apply the battery profile
# and switch the USB controller off (30 s), then:
#   A: L2 scaling on (L2 follows the CPUs: 384 MHz at the 384 MHz cap)
#   B: L2 pinned at 1350 MHz (pin_max=1), the Boot #34 behaviour
# Guard: the gauge current must stay negative (discharging).
LOG=/root/q5-phase5-measure.log
BAT=/sys/class/power_supply/max170xx_battery
L2=/sys/module/rainier_l2_scale/parameters
CF=/sys/devices/system/cpu/cpufreq
log() { echo "[$(date '+%H:%M:%S')] $*" >> "$LOG"; }
: > "$LOG"
log "phase5-measure started (pid $$)"
i=0
while [ "$(cat /sys/class/udc/*/state 2>/dev/null)" != "not attached" ]; do
	sleep 5; i=$((i + 1))
	[ $i -gt 240 ] && { log "TIMEOUT: USB still attached"; exit 1; }
done
log "USB detached"
sleep 60
log "power-mode=$(cat /run/q5-power-mode) udc=$(ls /sys/class/udc 2>/dev/null | wc -l) (0 = USB off)"
guard() { [ "$(cat $BAT/current_now)" -gt 0 ] && { log "INVALID: charging during [$1]"; echo 0 > $L2/pin_max; exit 1; }; }
phase() {
	guard "$1"; log "== $1: settle ${2}s, 30 x 2 s =="; sleep "$2"
	n=0
	while [ $n -lt 30 ]; do
		echo "SAMPLE $1 $(cat $BAT/current_now) $(cat $BAT/voltage_now)" >> "$LOG"
		n=$((n + 1)); sleep 2
	done
	log "$1 f=$(cat $CF/policy0/scaling_cur_freq)/$(cat $CF/policy1/scaling_cur_freq) l2=$(cat $L2/l2_khz) udc=$(ls /sys/class/udc 2>/dev/null | wc -l)"
	guard "$1"; log "== $1: done =="
}
echo 0 > $L2/pin_max
phase A-L2SCALE 20
echo 1 > $L2/pin_max
for p in $CF/policy*; do echo 486000 > $p/scaling_max_freq; echo 384000 > $p/scaling_max_freq; done
phase B-L2MAX 20
echo 0 > $L2/pin_max
for p in $CF/policy*; do echo 486000 > $p/scaling_max_freq; echo 384000 > $p/scaling_max_freq; done
phase A2-L2SCALE 20
log "DONE (replug USB: q5-powerd should bring usb0 back)"
