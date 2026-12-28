#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import os,struct,sys,time
# inj.py: key NAMES.. | tap X Y | swipe DX DY   through the phone's own input devices
F="llHHi"
def dev(n):
    for e in os.listdir("/sys/class/input"):
        if e.startswith("event") and n in open("/sys/class/input/%s/device/name"%e).read(): return os.open("/dev/input/"+e,os.O_WRONLY)
def ev(fd,*l):
    for t,c,v in l+((0,0,0),): os.write(fd,struct.pack(F,0,0,t,c,v))
K=dict(zip("qwertyuiop",range(16,26)));K.update(zip("asdfghjkl",range(30,39)));K.update(zip("zxcvbnm",range(44,51)));K.update(enter=28,backspace=14,space=57,alt=56,shift=42,sym=100,mute=113,volup=115,voldown=114,power=116)
if sys.argv[1]=="key":
    kb=dev("PMIC8XXX");sd=dev("gpio-keys");pw=dev("pwrkey")
    for w in sys.argv[2:]:
        l=w.split("+"); 
        f=lambda k: pw if k=="power" else sd if k in("mute","volup","voldown") else kb
        for k in l: ev(f(k),(1,K[k],1)); time.sleep(.03)
        time.sleep(.08)
        for k in l[::-1]: ev(f(k),(1,K[k],0)); time.sleep(.03)
else:
    t=dev("Synaptics"); x,y=int(float(sys.argv[2])*3.125),int(float(sys.argv[3])*3.125)
    dx,dy=(int(float(a)*3.125) for a in sys.argv[4:6]) if len(sys.argv)>4 else (0,0)
    ev(t,(3,0x39,7),(3,0x35,x),(3,0x36,y),(1,330,1),(3,0,x),(3,1,y)); time.sleep(.05)
    for i in range(1,11 if dx or dy else 1):
        a,b=x+dx*i//10,y+dy*i//10; ev(t,(3,0x35,a),(3,0x36,b),(3,0,a),(3,1,b)); time.sleep(.03)
    ev(t,(3,0x39,-1),(1,330,0))
