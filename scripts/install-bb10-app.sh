#!/usr/bin/env bash
# Install the "Start Linux" app and the kernel it starts. Run in WSL, twice:
#
#   bash scripts/install-bb10-app.sh card    phone runs Linux: put the boot bundle on the microSD card
#   bash scripts/install-bb10-app.sh app     phone runs BB10:  install the app
#
# "card" is needed again whenever the app should start a newer kernel
# (after pack-q5-bundle.sh). It copies no modules: kexec-q5.sh does that.
# "app" goes through BB10's own installer, like any other app. The app is removed
# the usual way: hold its icon, then the bin.
set -euo pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$REPO/artifacts/rainier-sysadmin/bb10"
die() { echo "ERROR: $*" >&2; exit 1; }

case "${1:-}" in
card)
    q5() { ssh.exe -o ConnectTimeout=5 -o BatchMode=yes "${Q5:-root@172.16.42.1}" "$@"; }
    f="$SRC/rainier-boot.bundle"
    [[ -s "$f" ]] || die "no bundle: run scripts/pack-q5-bundle.sh"
    sum=$(sha256sum < "$f" | cut -c1-64)
    q5 "set -e; m=\$(mktemp -d); mount /dev/mmcblk0p1 \$m
        trap 'umount \$m; rmdir \$m' EXIT
        mkdir -p \$m/linux; cat > \$m/linux/new
        [ \$(sha256sum < \$m/linux/new | cut -c1-64) = $sum ] || { rm \$m/linux/new; echo 'copy differs' >&2; exit 1; }
        mv \$m/linux/new \$m/linux/rainier-boot.bundle; sync" < "$f" || die "the copy failed; is the phone running Linux?"
    echo "kernel on the card: linux/rainier-boot.bundle ($sum)"
    ;;
app)
    bb() { ssh.exe -o ConnectTimeout=10 -o BatchMode=yes bbq5 "$@"; }
    f="$SRC/start-linux.bar"
    [[ -s "$f" ]] || die "no app: run scripts/build-bb10-app.sh"
    # Short path: the installer stays silent for long ones (bb2droid's finding).
    # /dev/shmem is RAM, so nothing is written to the internal storage by hand; /tmp is
    # not always (docs/BB10-APP.md). The card does not work: the installer may not read
    # it ("failure 533 Permission denied").
    bar=/dev/shmem/q5.bar
    bb "cat > $bar" < "$f" || die "BB10 does not answer over USB, or its memory is full"
    [[ "$(bb "cksum < $bar" </dev/null | tr -d '\r' | awk '{print $1,$2}')" == "$(cksum < "$f" | awk '{print $1,$2}')" ]] || die "the copy differs"
    bb 'sh -s' <<'EOS'
main() {
B=/dev/shmem/q5.bar
J=/pps/system/installer/upd/current/job.q5.bar
chmod 666 $B 2>/dev/null
rm -f $J
print "action::install\npackage_location::$B\nextras::" > $J
chmod 666 $J
n=0
while [ $n -lt 90 ]; do
	# awk alone fails on a PPS object this long ("Message too long")
	r=$(cat $J 2>/dev/null | awk '{ i = index($0, "result::"); if (i) print substr($0, i + 8) }')
	[ -n "$r" ] && break
	/usr/bin/sleep 1
	n=$((n + 1))
done
[ "$r" = success ] || cat $J
rm -f $J $B
print "installer: ${r:-no answer}"
[ "$r" = success ]
}
main < /dev/null
EOS
    echo "Installed. Tap Start Linux on the home screen, and begin with Check only."
    ;;
*)
    sed -n '2,13p' "$0"; exit 2 ;;
esac
