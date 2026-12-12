#!/bin/sh
# SPDX-License-Identifier: MIT
# Rainier Boot #40 power measurement (same method as q5-phase6-measure.sh).
#   setsid /bin/sh /root/q5-phase7-measure.sh </dev/null >/dev/null 2>&1 &
# Enables q5-powerd's USB gadget detach for this run only. Waits (max 20 min)
# for USB unplug, then:
#   A0: USB gadget attached (held by /run/q5-usb-keep), panel on
#   A1: USB gadget detached by q5-powerd, panel on
#   B:  A1 + panel asleep (DCS Display Off + Sleep In)
#   A2: panel awake again
# On replug q5-powerd must re-attach the gadget (checked by hand afterwards).
LOG=/root/q5-phase7-measure.log
BAT=/sys/class/power_supply/max170xx_battery
CMD=/sys/devices/platform/q20-fb/cmd
G=/sys/kernel/config/usb_gadget/rainier/UDC
log() { echo "[$(date '+%H:%M:%S')] $*" >> "$LOG"; }
: > "$LOG"
log "phase7-measure started (pid $$)"
touch /run/q5-usb-keep /etc/rainier/usb-detach
i=0
while [ "$(cat /sys/class/udc/*/state 2>/dev/null)" != "not attached" ]; do
	sleep 5; i=$((i + 1))
	[ $i -gt 240 ] && { log "TIMEOUT: USB still attached"; rm -f /run/q5-usb-keep /etc/rainier/usb-detach; exit 1; }
done
log "USB unplugged"
sleep 60
log "power-mode=$(cat /run/q5-power-mode) UDC='$(cat $G)'"
finish() { echo pwake > $CMD; rm -f /run/q5-usb-keep; }
guard() { [ "$(cat $BAT/current_now)" -gt 0 ] && { log "INVALID: charging during [$1]"; finish; exit 1; }; }
phase() {
	guard "$1"; log "== $1: settle ${2}s, 30 x 2 s (UDC='$(cat $G)') =="; sleep "$2"
	n=0
	while [ $n -lt 30 ]; do
		echo "SAMPLE $1 $(cat $BAT/current_now) $(cat $BAT/voltage_now)" >> "$LOG"
		n=$((n + 1)); sleep 2
	done
	guard "$1"; log "== $1: done =="
}
phase A0-USB-ON 20
rm -f /run/q5-usb-keep
sleep 40
phase A1-USB-DETACHED 20
echo psleep > $CMD
phase B-PANEL-ASLEEP 20
echo pwake > $CMD
phase A2-PANEL-AWAKE 20
log "DONE: replug now; q5-powerd should re-attach (UDC now '$(cat $G)')"
