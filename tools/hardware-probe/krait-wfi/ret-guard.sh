#!/bin/sh
# SPDX-License-Identifier: MIT
# Rainier Phase 4 retention guard. Run pinned to CPU0:
#   taskset -c 0 sh ret-guard.sh [TARGET_CPU] [SECONDS] > /root/ret-guard.log
# Every second: can TARGET_CPU run a task within 2 s, and state1 usage/time
# on both CPUs. Each line also goes to /dev/kmsg, so it survives in ramoops
# (pstore) if the phone hangs. On two consecutive failures it re-disables
# state1 on the target CPU.
T=${1:-1}
N=${2:-120}
S=/sys/devices/system/cpu
fails=0
i=0
while [ "$i" -lt "$N" ]; do
	if timeout 2 taskset -c "$T" true; then ok=OK; fails=0; else ok=STALL; fails=$((fails + 1)); fi
	l="ret-guard t=$i cpu$T=$ok"
	for c in 0 1; do
		d=$S/cpu$c/cpuidle/state1
		l="$l | cpu$c s1 dis=$(cat $d/disable) n=$(cat $d/usage) us=$(cat $d/time) f=$(cat $S/cpu$c/cpufreq/scaling_cur_freq)"
	done
	echo "$l"
	echo "$l" > /dev/kmsg
	if [ "$fails" -ge 2 ]; then
		echo 1 > "$S/cpu$T/cpuidle/state1/disable"
		echo "ret-guard: STALL x2, state1 re-disabled on cpu$T" | tee /dev/kmsg
	fi
	i=$((i + 1))
	sleep 1
done
