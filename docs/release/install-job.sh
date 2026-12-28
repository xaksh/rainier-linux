# SPDX-License-Identifier: MIT
# Runs in BB10's root shell: hands /dev/shmem/q5.bar (RAM) to BB10's own app
# installer. Sent by install-app.bat and install-app.sh. "q5-installed" = done.
main() {
B=/dev/shmem/q5.bar
J=/pps/system/installer/upd/current/job.q5.bar
[ -s $B ] || { print "The app file did not arrive."; return 1; }
chmod 666 $B 2>/dev/null
rm -f /pps/system/installer/upd/current/job.q5.bar
print "action::install\npackage_location::$B\nextras::" > $J
chmod 666 $J
n=0
while [ $n -lt 90 ]; do
	r=$(cat $J 2>/dev/null | awk '{ i = index($0, "result::"); if (i) print substr($0, i + 8) }')
	[ -n "$r" ] && break
	/usr/bin/sleep 1
	n=$((n + 1))
done
[ "$r" = success ] || cat $J
rm -f /pps/system/installer/upd/current/job.q5.bar /dev/shmem/q5.bar
if [ "$r" = success ]; then print "q5-installed"; else print "BB10's installer: ${r:-no answer}"; return 1; fi
}
main < /dev/null
