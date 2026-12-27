#!/bin/bash
# On the phone: run.sh "<command>" ...   each goes to the test module
set -e
if [ ! -d /sys/module/rainier_pc ]; then
	sync
	insmod "$(dirname "$0")/rainier_pc.ko" cpu_suspend_addr=0x$(awk '$3=="cpu_suspend"{print $1}' /proc/kallsyms)
fi
c=/sys/kernel/debug/rainier_pc/cmd
for x in "$@"; do echo "-- $x"; sync; echo "$x" > $c; cat $c; done
