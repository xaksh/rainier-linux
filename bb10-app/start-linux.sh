# SPDX-License-Identifier: MIT
#
# start-linux.sh - the BB10 -> Linux handoff, done on the phone itself.
#
# The Start Linux app (main.c) starts AutoRoot's root shell (/base/bin/__root) and
# sends it this file on standard input, followed by one line:
#     q5_main <mode> <app folder>      mode: check = stop before the jump, go = start Linux
# It follows scripts/fire-q5-handoff.sh, which does the same steps from a PC.
#
# Output, one line each, read by the app:
#     Q5|STEP|<n>       step n begins (1 card, 2 tools, 3 memory, 4 watchdog, 5 start)
#     Q5|LEFT|<s>       seconds until BB10's next watchdog pet
#     Q5|READY          waits for the line "fire" on standard input; anything else stops
#     Q5|FIRE           no way back from here
#     Q5|CHECKED        mode check: everything passed
#     Q5|FAIL|<text>    stopped; BB10 stays on
# Every other line is detail for the log.
#
# Cancel: the app closes the pipe. The next line written here then ends the script.
# Until Q5|FIRE nothing has happened that BB10 would notice, apart from two small
# memory reservations that last until the next restart.
#
# Writes: files /dev/shmem/rainier-* (RAM), and linux/last-start.log and linux/bb10-* on
# the microSD card.
# Never writes to the internal storage. /tmp must not be used: a folder made below it
# lands on /dev/emmc/user0 (VERIFIED on the Q5, df -n). /dev/shmem has no folders, and
# BB10 runs no programs from it, so the tools run from the app's own folder.
# BB10's shell has no printf, head, tr, od, find or grep -o.

q5_emit() { print -r - "$1" || exit 1; [ -n "$LOG" ] && print -r - "$1" >> "$LOG" 2>/dev/null; return 0; }
q5_step() { q5_emit "Q5|STEP|$1"; }
q5_fail() { q5_emit "Q5|FAIL|$1"; q5_clean; sync; exit 1; }
q5_clean() { rm -f "$D"app.* "$D"tzwdt.state 2>/dev/null; }
q5_show() { # the interesting lines of a tool's output, into the log
	awk '/RESULT|REFUSED|WARN|header check|tzbuf|left/ { print "  " $0 }' "$1" > "$1.short" 2>/dev/null
	while read -r q5_l; do q5_emit "  $q5_l"; done < "$1.short"
}
# last value of "key=value" in a file
q5_val() { awk -v k="$2=" '{ for (i = 1; i <= NF; i++) if (index($i, k) == 1) v = substr($i, length(k) + 1) } END { print v }' "$1"; }
q5_uint() { case $1 in "" | *[!0-9]*) return 1 ;; esac; return 0; }

# One export of the TrustZone watchdog state. 0 = usable now. Sets TOK and LEFT.
q5_export() {
	rm -f "${D}tzwdt.state"
	"$APP/tzwdt-state" export "${D}tzwdt.state" > "${D}app.export" 2>&1 < /dev/null
	TOK=$(awk '/RESULT/ && /rc=0 EXPORTED token=/ { i = index($0, "token="); v = substr($0, i + 6) } END { print v }' "${D}app.export")
	LEFT=$(q5_val "${D}app.export" left_s); LEFT=${LEFT%%.*}
	q5_uint "$LEFT" || LEFT=
	q5_emit "  export token=${TOK:-none} left_s=${LEFT:-?}"
	[ "$TOK" = MATCH ] && [ -n "$LEFT" ] && [ "$LEFT" -gt "$NEED_S" ]
}

# Wait for BB10's next pet (every 480 s), then export at once: the state can only be
# confirmed until another TrustZone command reuses the same buffer.
q5_watchdog() {
	wd_try=1
	while :; do
		q5_export && return 0
		[ -n "$TOK" ] && break
		# not "too early" but an error of the tool: waiting for the pet would not help
		# seen after the app was replaced twice without a restart, although pathtrust -t said trusted
		awk '/Operation not permitted/ { f = 1 } END { exit f ? 0 : 1 }' "${D}app.export" &&
			q5_fail "BB10 blocks the app's watchdog tool. Restart the phone and try again."
		[ $wd_try -ge 3 ] && q5_fail "Could not read BB10's watchdog: $(awk '/RESULT/ { sub(/.*RESULT /, ""); v = $0 } END { print v }' "${D}app.export")"
		$SLEEP 1
		wd_try=$((wd_try + 1))
	done
	wd_cycle=1
	while [ $wd_cycle -le 3 ]; do
		[ -n "$LEFT" ] || q5_fail "Could not read BB10's watchdog. Restart BB10 and try again."
		# by the clock: counting sleeps would arrive seconds late after eight minutes
		wd_end=$((SECONDS + LEFT))
		while [ "$SECONDS" -lt "$wd_end" ]; do
			q5_emit "Q5|LEFT|$((wd_end - SECONDS))"
			$SLEEP 1
		done
		q5_emit "Q5|LEFT|0"
		wd_try=1
		while [ $wd_try -le 10 ]; do
			q5_export && return 0
			$SLEEP 1
			wd_try=$((wd_try + 1))
		done
		wd_cycle=$((wd_cycle + 1))
	done
	q5_fail "The watchdog timing did not line up after three tries. Try again."
}

# This phone's own Wi-Fi, Bluetooth and camera files, from BB10 to linux/bb10-* on the
# card. They belong to BlackBerry, Broadcom and ST and may not be passed on, so the Linux
# image comes without them and each phone supplies its own. Linux works without them,
# only those parts do not: nothing here stops the start.
q5_own_file() { # <name on the card> <where BB10 may have it...>
	of_to=$CARD/linux/bb10-$1; of_name=$1; shift
	for of_from in "$@"; do
		[ -s "$ROOT$of_from" ] || continue
		of_sum=$(cksum < "$ROOT$of_from")
		[ -s "$of_to" ] && [ "$(cksum < "$of_to")" = "$of_sum" ] && return 0
		if cp "$ROOT$of_from" "$of_to" 2>/dev/null && [ "$(cksum < "$of_to")" = "$of_sum" ]; then
			q5_emit "  copied $of_name from BB10"
		else
			rm -f "$of_to" 2>/dev/null
			q5_emit "  WARN could not copy $of_name to the card"
		fi
		return 0
	done
	q5_emit "  WARN BB10 has no $of_name file"
}
q5_own_files() {
	q5_own_file wifi.bin /lib/firmware/bcm/firmware_bcm4334.bin /base/lib/firmware/bcm/firmware_bcm4334.bin
	# BB10's link to the settings for this model
	q5_own_file wifi.txt /var/wlan/bcm_cfg.ini
	q5_own_file bluetooth.hcd /lib/firmware/bluetooth/BCM_BCM4334_R044_Nevada.hcd /base/lib/firmware/bluetooth/BCM_BCM4334_R044_Nevada.hcd
	q5_own_file camera.so /base/lib/libOsprey_VB6955_5M_Bayer.so /lib/libOsprey_VB6955_5M_Bayer.so
}

q5_loader() { # <output file> <extra arguments...>
	ql_out=$1; shift
	ql_try=1
	while :; do
		"$APP/handoff-loader" handoff "$@" --blob "${D}app.bundle" \
			--pmem-base 0xbfefb000 --park-base 0xbff7b000 \
			--tzwdt-state "${D}tzwdt.state" > "$ql_out" 2>&1 < /dev/null
		ql_rc=$?
		# the memory map changed under the loader: it backed out before stopping anything
		case $(q5_verdict "$ql_out") in REFUSED-TABLE-UNSTABLE) ;; *) return $ql_rc ;; esac
		[ $ql_try -ge 3 ] && return $ql_rc
		ql_try=$((ql_try + 1))
	done
}
q5_verdict() { awk '/LOADER RESULT/ { v = $NF } END { print v }' "$1"; }

q5_main() {
	MODE=$1
	APP=$2
	PATH=${Q5_BIN:+$Q5_BIN:}/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/base/bin
	export PATH
	umask 077
	LOG=
	# Q5_* are set only by test/script-test.sh
	D=${Q5_DIR:-/dev/shmem/rainier-}    # start of every temporary file name; tzwdt-state accepts no other
	CARD=${Q5_CARD:-/accounts/1000/removable/sdcard}
	SD=${Q5_SD:-/dev/emmc/sd0}
	PT=${Q5_PT:-/proc/boot/pathtrust}
	SLEEP=${Q5_SLEEP:-/usr/bin/sleep}
	PROC=${Q5_PROC:-/proc}
	ROOT=${Q5_ROOT:-}
	BUNDLE=$CARD/linux/rainier-boot.bundle
	# a closed pipe (cancel) must end in q5_emit's exit, so that the RAM is freed
	trap '' PIPE
	trap q5_clean EXIT
	NEED_S=60
	case $MODE in check | go) ;; *) q5_fail "Unknown mode." ;; esac
	[ "$(ls -ldn $PROC/$$/as 2>/dev/null | awk '{ print $3 }')" = 0 ] || q5_fail "No root access. Is AutoRoot still active?"

	# The memory map in the tools and the kernel was measured on this board only (the
	# SQR100-3). The tools check BB10's version themselves (10.3.3.3216).
	q5_board=$(uname -m 2>/dev/null)
	case $q5_board in
	MSM8960*_R094_*) ;;
	*) q5_fail "This phone is not a Q5 SQR100-3 (board: ${q5_board:-unknown}). Linux was only tested on that model." ;;
	esac

	q5_step 1
	[ -d "$CARD" ] || q5_fail "No microSD card found."
	[ -s "$BUNDLE" ] || q5_fail "The card has no Linux kernel (linux/rainier-boot.bundle)."
	LOG=$CARD/linux/last-start.log
	{ rm -f "$LOG"; date > "$LOG"; } 2>/dev/null || LOG=
	q5_own_files

	q5_step 2
	q5_clean
	for t in pmem-object tzwdt-state handoff-loader; do
		[ -x "$APP/$t" ] || q5_fail "The app is incomplete ($t). Install it again."
		# must come before the first start of the file
		"$PT" "!$APP/$t" > /dev/null 2>&1 || q5_fail "BB10 did not accept $t (pathtrust)."
	done
	cp "$BUNDLE" "${D}app.bundle" || q5_fail "Could not read the kernel from the card."
	[ "$(cksum < "$BUNDLE")" = "$(cksum < "${D}app.bundle")" ] || q5_fail "Copying the kernel failed."

	q5_step 3
	for r in "bb2droid_trace 80000" "bb2droid_park 1000"; do
		"$APP/pmem-object" reserve $r > "${D}app.reserve" 2>&1 < /dev/null
		q5_show "${D}app.reserve"
		awk '/PMEM RESULT rc=0/ { f = 1 } END { exit f ? 0 : 1 }' "${D}app.reserve" ||
			q5_fail "Could not reserve memory. Restart BB10 and try again."
	done

	q5_step 4
	q5_watchdog
	# every check of the real start, with nothing stopped
	q5_loader "${D}app.check" --check --min-left-s "$NEED_S"
	q5_rc=$?
	q5_show "${D}app.check"
	[ $q5_rc = 0 ] || q5_fail "The start check failed: $(q5_verdict "${D}app.check")"
	if [ "$MODE" = check ]; then
		q5_clean
		q5_emit "Q5|CHECKED"
		sync
		exit 0
	fi

	q5_step 5
	q5_emit "Q5|READY"
	read -r q5_go || exit 1
	[ "$q5_go" = fire ] || { q5_clean; exit 1; }
	# the card's power supply has to be on when Linux takes over
	( dd if="$SD" of=/dev/null bs=65536 count=4096 > /dev/null 2>&1 < /dev/null & )
	$SLEEP 1
	q5_emit "Q5|FIRE"
	sync
	q5_loader "${D}app.fire" --min-left-s "$NEED_S"
	# still here: the loader refused, and BB10 was not touched
	q5_show "${D}app.fire"
	q5_fail "Linux did not start: $(q5_verdict "${D}app.fire")"
}
