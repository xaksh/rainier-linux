import time,subprocess,os,sys
def st():
    v=[int(x) for x in open("/proc/stat").readline().split()[1:]]; return sum(v), v[3]+v[4]
def run(name,f):
    a=st(); t=time.time(); n=f(); d=time.time()-t; b=st()
    r.append("%-34s %6.2f s  CPU busy %3.0f%% of both cores %s"%(name,d,100-100*(b[1]-a[1])/(b[0]-a[0]),n or ""))
w=sys.stdout.write; fl=sys.stdout.flush; r=[]
L="".join(chr(33+(i*7)%90) for i in range(60))
def burst():
    for i in range(20000): w("%06d %s\n"%(i,L))
    fl(); w("\033[6n"); fl(); os.read(0,20)
def paced(clear):
    def f():
        for k in range(300):
            if clear: w("\033[H"+"\n".join("%04d %s"%(k*31+j,L[(k+j)%30:][:30]) for j in range(24)))
            else: w("%06d %s\n"%(k,L[:30]))
            fl(); time.sleep(1/60)
    return f
import tty,termios; o=termios.tcgetattr(0); tty.setcbreak(0)
time.sleep(1); run("idle",lambda: time.sleep(5)); run("20000 lines as fast as possible",burst)
run("scroll 1 line, 60 times a second",paced(0)); run("whole screen, 60 times a second",paced(1))
termios.tcsetattr(0,termios.TCSANOW,o)
open("/tmp/bn-"+sys.argv[1],"w").write("\n".join(r)+"\n")
