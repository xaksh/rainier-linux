#!/bin/sh
# SPDX-License-Identifier: MIT
# Rainier Phase 4b power measurement (same method as q5-phase4-measure.sh).
#   setsid /bin/sh /root/q5-phase4b-measure.sh </dev/null >/dev/null 2>&1 &
# Waits (max 20 min) for USB unplug, then:
#   A: active idle, schedutil, Wi-Fi up
#   B: both CPUs pinned to 384 MHz (userspace governor)
#   C: schedutil again, msm_hsusb (ci_hdrc / USB PHY) driver unbound; rebound after
# Guard: the gauge current must stay negative (discharging); a positive
# reading means the cable is back and the run is INVALID.
LOG=/root/q5-phase4b-measure.log
BAT=/sys/class/power_supply/max170xx_battery
UDC=/sys/class/udc/ci_hdrc.0/state
USBDRV=/sys/bus/platform/drivers/msm_hsusb
CF=/sys/devices/system/cpu/cpufreq
log() { echo "[$(date '+%H:%M:%S')] $*" >> "$LOG"; }
restore() {
	if [ ! -e "$USBDRV/12500000.usb" ]; then
		echo 12500000.usb > "$USBDRV/bind" 2>>"$LOG"
		sleep 3
		# the rebind recreates usb0 unconfigured (Boot #33 finding)
		ip addr add 172.16.42.1/24 dev usb0 2>/dev/null
		ip link set usb0 up
	fi
	for p in $CF/policy*; do echo schedutil > $p/scaling_governor; done
}
: > "$LOG"
log "phase4b-measure started (pid $$)"
i=0
while [ "$(cat $UDC 2>/dev/null)" != "not attached" ]; do
	sleep 5; i=$((i + 1))
	[ $i -gt 240 ] && { log "TIMEOUT: USB still attached"; exit 1; }
done
log "USB detached; power-mode=$(cat /run/q5-power-mode 2>/dev/null)"
guard() { [ "$(cat $BAT/current_now)" -gt 0 ] && { log "INVALID: charging during [$1]"; restore; exit 1; }; }
phase() {
	guard "$1"; log "== $1: settle ${2}s, 30 x 2 s =="; sleep "$2"
	n=0
	while [ $n -lt 30 ]; do
		echo "SAMPLE $1 $(cat $BAT/current_now) $(cat $BAT/voltage_now)" >> "$LOG"
		n=$((n + 1)); sleep 2
	done
	log "$1 f=$(cat $CF/policy0/scaling_cur_freq)/$(cat $CF/policy1/scaling_cur_freq)"
	guard "$1"; log "== $1: done =="
}
phase A-FLOOR 30
for p in $CF/policy*; do echo userspace > $p/scaling_governor; echo 384000 > $p/scaling_setspeed; done
phase B-PIN384 30
for p in $CF/policy*; do echo schedutil > $p/scaling_governor; done
echo 12500000.usb > "$USBDRV/unbind" 2>>"$LOG"; log "msm_hsusb unbound rc=$?"
phase C-USB-UNBOUND 30
restore
log "msm_hsusb rebound: $(ls $USBDRV | grep -c 12500000) ; DONE (replug USB)"
