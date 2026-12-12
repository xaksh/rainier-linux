#!/bin/sh
# SPDX-License-Identifier: MIT
# Rainier Boot #39 power measurement (same method as q5-phase5-measure.sh).
#   setsid /bin/sh /root/q5-phase6-measure.sh </dev/null >/dev/null 2>&1 &
# Waits (max 20 min) for USB unplug, settles 60 s, then:
#   A:   scanout running (as today)
#   B1:  fb blank, pocket_stop=1 (MDP timing generator off)
#   B2:  fb blank, pocket_stop=2 (also DSI PLL/PHY/host off)
#   C:   B2 + Wi-Fi off (wifi-off)
#   A2:  everything restored (unblank, wifi-up)
# Guard: the gauge current must stay negative (discharging).
LOG=/root/q5-phase6-measure.log
BAT=/sys/class/power_supply/max170xx_battery
FBP=/sys/module/rainier_fb/parameters
BL=/sys/class/graphics/fb0/blank
log() { echo "[$(date '+%H:%M:%S')] $*" >> "$LOG"; }
: > "$LOG"
log "phase6-measure started (pid $$)"
echo 0 > $FBP/blank_max_ms
i=0
while [ "$(cat /sys/class/udc/*/state 2>/dev/null)" != "not attached" ]; do
	sleep 5; i=$((i + 1))
	[ $i -gt 240 ] && { log "TIMEOUT: USB still attached"; exit 1; }
done
log "USB detached"
sleep 60
log "power-mode=$(cat /run/q5-power-mode)"
restore() { echo 0 > $BL; /usr/local/bin/wifi-up >/dev/null 2>&1; }
guard() { [ "$(cat $BAT/current_now)" -gt 0 ] && { log "INVALID: charging during [$1]"; restore; exit 1; }; }
phase() {
	guard "$1"; log "== $1: settle ${2}s, 30 x 2 s =="; sleep "$2"
	n=0
	while [ $n -lt 30 ]; do
		echo "SAMPLE $1 $(cat $BAT/current_now) $(cat $BAT/voltage_now)" >> "$LOG"
		n=$((n + 1)); sleep 2
	done
	guard "$1"; log "== $1: done =="
}
phase A-RUNNING 20
echo 1 > $FBP/pocket_stop; echo 1 > $BL
phase B1-TG-OFF 20
echo 0 > $BL; sleep 1
echo 2 > $FBP/pocket_stop; echo 1 > $BL
phase B2-DSI-OFF 20
/usr/local/bin/wifi-off
phase C-DSI-WIFI-OFF 20
restore
phase A2-RESTORED 30
log "DONE ($(dmesg | grep -c 'pocket: unblank') unblanks)"
