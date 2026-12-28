#!/bin/bash
# SPDX-License-Identifier: MIT
# sway_redraw.sh type|tap|tapwait|swipe|power|rofi|open: do that on the phone, then
# compare the panel with a full redraw.  The mouse pointer itself may differ.
export SWAYSOCK=$(ls -t /run/user/0/sway-ipc.0.*.sock | head -1); cd "$(dirname "$0")"
[ $(swaymsg -t get_tree | grep -c '"app_id": "foot"') -ge 2 ] || { swaymsg -- exec foot >/dev/null; sleep 2; }
pkill rofi; swaymsg focus right >/dev/null
case $1 in
type) python3 inj.py key l s enter;;
tap) python3 inj.py tap 100 400; sleep .5; python3 inj.py tap 600 400;;
tapwait) python3 inj.py tap 100 400; sleep .5; python3 inj.py tap 600 400; sleep 2;;
swipe) python3 inj.py swipe 500 300 0 200;;
power) python3 inj.py key power; sleep 1; python3 inj.py key power; sleep 1.2;;
rofi) python3 inj.py key alt+space; sleep 1.5; python3 inj.py tap 100 100; sleep .3; pkill rofi;;
open) swaymsg -- exec foot >/dev/null; sleep 1.5; swaymsg kill >/dev/null;;
esac; sleep .3
printf "%-8s" $1
pkill -STOP -f q5-status; sleep .4; q5-scanshot /tmp/a.png >/dev/null
swaymsg workspace 9 >/dev/null; sleep .4; swaymsg workspace 1 >/dev/null; sleep .6; q5-scanshot /tmp/b.png >/dev/null
pkill -CONT -f q5-status
python3 - <<'P'
import zlib,struct
def px(f):
    d=open(f,"rb").read(); i=8; z=b""
    while i<len(d):
        n,=struct.unpack(">I",d[i:i+4])
        if d[i+4:i+8]==b"IDAT": z+=d[i+8:i+8+n]
        i+=n+12
    r=zlib.decompress(z); return [r[y*2161+1:(y+1)*2161] for y in range(720)]
a,b=px("/tmp/a.png"),px("/tmp/b.png")
bad=[(x,y) for y in range(720) if a[y]!=b[y] for x in range(720) if a[y][x*3:x*3+3]!=b[y][x*3:x*3+3]]
print("pixels that differ from a full redraw:",len(bad), (min(x for x,y in bad),max(x for x,y in bad),min(y for x,y in bad),max(y for x,y in bad)) if bad else "")
if len(bad) > 1000:
    r=[]
    for dy in range(-9,10):
        for dx in range(-9,10): r.append((sum(a[y][x*3:x*3+3]==b[y+dy][(x+dx)*3:(x+dx)*3+3] for y in range(34,240,3) for x in range(400,700,2)),dx,dy))
    print("  shift", sorted(r)[-3:])
    print("  rows with content, now / right:", [[y for y in range(23,256) if len(set(p[y][x*3:x*3+3] for x in range(384,716)))>1][:14] for p in (a,b)])
P
