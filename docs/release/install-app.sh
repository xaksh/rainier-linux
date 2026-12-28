#!/bin/sh
# SPDX-License-Identifier: MIT
# Installs the Start Linux app on a rooted BlackBerry Q5 connected by USB (macOS, Linux).
#   sh install-app.sh [path of the SSH key that opens root on the phone]
# The phone must run BB10, be unlocked and have its screen on.
cd "$(dirname "$0")" || exit 1
KEY=${1:-$HOME/.ssh/id_rsa}
[ -f "$KEY" ] || { echo "No SSH key at $KEY. Run: sh install-app.sh PATH-OF-YOUR-KEY" >&2; exit 1; }
# BB10's SSH server is old and only knows old kinds of keys
bb() { ssh -i "$KEY" -o ConnectTimeout=10 -o HostKeyAlgorithms=+ssh-rsa -o PubkeyAcceptedAlgorithms=+ssh-rsa root@169.254.0.1 "$@"; }
bb "cat > /dev/shmem/q5.bar" < start-linux.bar || { echo "The phone does not answer at 169.254.0.1. Is BB10 running and unlocked, and is the key right?" >&2; exit 1; }
[ "$(bb 'cksum < /dev/shmem/q5.bar' < /dev/null | tr -d '\r' | awk '{print $1, $2}')" = "$(cksum < start-linux.bar | awk '{print $1, $2}')" ] || { echo "The copy on the phone differs. Try again." >&2; exit 1; }
out=$(bb "sh -s" < install-job.sh); echo "$out"
case $out in *q5-installed*) echo "Installed. Open Start Linux and begin with Check only." ;; *) exit 1 ;; esac
