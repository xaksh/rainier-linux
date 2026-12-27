#!/bin/bash
# SPDX-License-Identifier: MIT
# On the phone, on the charger: run.sh <seconds> <rounds> "<gpu mmfab l2 rpm sleep_bus>" ...
# Suspends with each setting in turn; log in /root/deep.log. The charger current
# goes up by what the phone saves (gauge average, about 11 s).
exec > /root/deep.log 2>&1
S=$1 R=$2; shift 2
B=/sys/class/power_supply/max170xx_battery W=/sys/class/rtc/rtc0/wakealarm
P=/sys/module/rainier_deep/parameters C=/sys/module/cpuidle_qcom_spm/parameters
[ -d /sys/module/rainier_deep ] || insmod "$(dirname "$0")/rainier_deep.ko" || exit 1
for p in /sys/devices/system/cpu/cpufreq/policy*; do
	echo "$(cat $p/scaling_governor)" > /run/gov.${p##*/}; echo powersave > $p/scaling_governor
done
echo 1 > /sys/class/graphics/fb0/blank; sleep 2
for r in $(seq $R); do for m in "$@"; do
	set -- $m "$@"; echo $1 > $P/gpu; echo $2 > $P/mmfab_khz; echo $3 > $P/l2; echo $4 > $P/rpm; echo $5 > $P/sleep_bus; shift 5
	a=$(cat /sys/class/rtc/rtc0/since_epoch); echo 0 > $W; echo +$S > $W
	echo "-- deep $r: $m" > /dev/kmsg; sync
	echo freeze > /sys/power/state; rc=$?
	echo "$r [$m] rc $rc avg $(cat $B/current_avg) mV $(cat $B/voltage_now) slept $(($(cat /sys/class/rtc/rtc0/since_epoch)-a)) l2 $(cat $P/n_l2) rpm $(cat $P/n_rpm) sts $(printf %x $(cat $P/l2_sts)) done $(cat $P/n_done) ab $(cat $P/n_abort) normal $(cat $C/spc_done)"
	sync; sleep 2
done; done
echo 0 > $P/gpu; echo 0 > $P/mmfab_khz; echo 0 > $P/l2; echo 0 > $P/rpm
for p in /sys/devices/system/cpu/cpufreq/policy*; do cat /run/gov.${p##*/} > $p/scaling_governor; done
echo 0 > /sys/class/graphics/fb0/blank
dmesg | grep -E "rainier-deep|-- deep|WARNING|Oops|panel:|underrun" | tail -40; echo end; sync
