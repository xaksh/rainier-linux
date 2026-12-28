#!/bin/sh
export LANG=C.UTF-8
export LC_ALL=C.UTF-8
xrdb -merge /root/.Xresources 2>/dev/null
setxkbmap -layout q5 2>/dev/null
xset s off -dpms 2>/dev/null
xsetroot -solid "#0d1117" 2>/dev/null
/usr/local/bin/q5-pwrkeyd >/run/q5-pwrkeyd.log 2>&1 &
/usr/local/bin/q5-touchd >/run/q5-touchd.log 2>&1 &
/usr/local/bin/q5-powerd >/run/q5-powerd.log 2>&1 &
exec dbus-launch --exit-with-session i3
