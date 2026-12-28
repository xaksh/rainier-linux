#!/bin/bash
# SPDX-License-Identifier: MIT
# sway_switch.sh a|b|c: start Sway, leave it (from a terminal, killed, screen off)
# and compare what the panel scans out with the picture i3 has.  Closes programs.
cd "$(dirname "$0")"
# sw.sh: switch desktops, compare what the panel scans out with fb0 / Sway
sc(){ q5-scanshot /tmp/z.png | head -1; }
chk(){ # wait for the desktop, then look at the panel
 for i in $(seq 40); do sleep .5; [ $1 = sway ] && pgrep -x foot >/dev/null && break; [ $1 = i3 ] && pgrep -x xfce4-terminal >/dev/null && break; done; sleep 2.5
 echo "$2 $1: $(sc) | $(cat /sys/devices/platform/rainier-kms/stats) | $(q5-backlight | head -1) | kms users $(lsmod | awk '$1=="rainier_kms"{print $3}')"; }
S(){ export SWAYSOCK=$(ls -t /run/user/0/sway-ipc.0.*.sock | head -1); }
go(){ q5-desktop sway >/dev/null 2>&1 </dev/null; sleep 2; chk sway "$1"; S; }
same(){ python3 inj.py key l s enter; sleep .6; q5-scanshot /tmp/p$1.png >/dev/null; DISPLAY=:0 scrot -o /tmp/x.png; python3 - $1 <<'P'
import sys,subprocess,zlib,struct
def rows(f):
    d=open(f,"rb").read(); i=8; z=b""; bpp=3
    while i<len(d):
        n,=struct.unpack(">I",d[i:i+4]); t=d[i+4:i+8]
        if t==b"IHDR": bpp={2:3,6:4}[d[i+17]]
        if t==b"IDAT": z+=d[i+8:i+8+n]
        i+=n+12
    r=zlib.decompress(z); L=720*bpp+1; out=[]; p=bytearray(L-1)
    for y in range(720):
        ft=r[y*L]; c=bytearray(r[y*L+1:(y+1)*L])
        if ft:
            for k in range(L-1):
                a=c[k-bpp] if k>=bpp else 0; b=p[k]; q=p[k-bpp] if k>=bpp else 0
                if ft==1: v=a
                elif ft==2: v=b
                elif ft==3: v=(a+b)//2
                else:
                    e=a+b-q; x,w,s=abs(e-a),abs(e-b),abs(e-q); v=a if x<=w and x<=s else b if w<=s else q
                c[k]=(c[k]+v)&255
        p=c; out.append([bytes(c[j:j+3]) for j in range(0,L-1,bpp)])
    return out
a,b=rows("/tmp/p%s.png"%sys.argv[1]),rows("/tmp/x.png")
print("   panel and i3 differ in", sum(x!=y for r,s in zip(a[40:],b[40:]) for x,y in zip(r,s)), "pixels below the bar; bright pixels", sum(max(x)>150 for r in a[40:] for x in r))
P
}
case $1 in
a) go A; swaymsg -- exec foot -c /etc/sway/foot.ini q5-desktop i3 >/dev/null; sleep 3; chk i3 "from a terminal"; same 1;;
b) go B; kill -9 $(pgrep -f "/usr/bin/sway -c /etc/sway/q5.conf"); sleep 2; chk i3 "killed"; same 2;;
c) go C; python3 inj.py key power; sleep 1; q5-desktop i3 >/dev/null 2>&1 </dev/null; sleep 6; chk i3 "screen off"; ls /run/q5-asleep; same 3; echo i3 > /etc/rainier/desktop;;
esac
dmesg | grep -i -E "oops|kms.*fail" | tail -3
