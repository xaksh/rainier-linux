#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Watch the Q5's Wi-Fi; run on the phone as root, one copy at a time.

  q5-wifi-watch.py SECONDS [BAD]   stop early after BAD bad seconds

Pings the router twice a second and logs a line a minute to /root/wifi-watch.log.
The firmware's counters are read once a minute and in bad seconds only: reading
them every second, for a moment from two programs, came just before an SDIO halt.
"""
import fcntl, struct, subprocess, sys, threading, time

secs = float(sys.argv[1])
stop_bad = int(sys.argv[2]) if len(sys.argv) > 2 else 10**9
lock = open("/run/q5-wifi-watch.lock", "w")
try:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
except OSError:
    sys.exit("already running")
got = []


def query(cmd, payload, length):
    head = struct.pack("<IiIII", cmd, length, 20, 0, 0)
    return subprocess.run(["iw", "dev", "wlan0", "vendor", "recvbin", "0x001018", "0x1", "-"],
                          input=head + payload, capture_output=True).stdout


def counters():
    """(time, noise, counters), or None while Wi-Fi is away"""
    try:
        o = query(262, b"counters\0", 2048)[4:]
        n = struct.unpack("<HH", o[:4])[1]
        noise = struct.unpack("<i", query(135, b"\0" * 4, 4)[4:8])[0]
        return time.time(), noise, struct.unpack("<%dI" % ((n - 4) // 4), o[4:n])
    except struct.error:
        return None


def router():
    """The default gateway, once there is one"""
    while True:
        words = subprocess.run(["ip", "-4", "route", "show", "default"],
                               capture_output=True, text=True).stdout.split()
        if "via" in words:
            return words[words.index("via") + 1]
        time.sleep(1)


def ping():
    while True:
        p = subprocess.Popen(["ping", "-i", "0.5", "-W", "1", router()],
                             stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        for line in p.stdout:
            if "ttl=" in line:
                got.append(time.time())
        time.sleep(1)


def rates(a, b):
    if not a or not b or b[0] - a[0] < 0.5 or len(a[2]) != len(b[2]):
        return None
    d = [y - x for x, y in zip(a[2], b[2])]
    return None if min(d) < 0 else [x / (b[0] - a[0]) for x in d]


threading.Thread(target=ping, daemon=True).start()
log = open("/root/wifi-watch.log", "a", buffering=1)
log.write(time.strftime("%F %T") + " start\n")
time.sleep(2)
good, bad, stamps = [], [], []
last, minute, minute_bad, was_bad, gap = counters(), 0, 0, False, None
end = time.time() + secs
while time.time() < end and len(stamps) < stop_bad:
    time.sleep(1)
    now = time.time()
    is_bad = not got or now - got[-1] > 1.6
    got[:-10] = []
    minute += 1
    if is_bad:
        minute_bad += 1
        stamps.append(time.strftime("%T"))
        gap = gap or (stamps[-1], got[-1] if got else now)
    elif gap:
        log.write("%s gap from %s, %.1f s\n" % (time.strftime("%F %T"), gap[0], got[-1] - gap[1]))
        gap = None
    if is_bad or was_bad or minute >= 60:
        new = counters()
        r = rates(last, new)
        if r and is_bad and was_bad:
            bad.append((new[1], r))
        elif r and not is_bad and not was_bad and not minute_bad:
            good.append((new[1], r))
        last = new
    was_bad = is_bad
    if minute >= 60:
        log.write("%s bad seconds %d noise %s\n" % (time.strftime("%F %T"), minute_bad,
                                                     last[1] if last else "no Wi-Fi"))
        minute = minute_bad = 0
mean = lambda x: sum(x) / len(x) if x else 0
out = ["bad seconds %d: %s" % (len(stamps), " ".join(stamps[:60])),
       "samples good %d bad %d, noise %.1f / %.1f" % (len(good), len(bad), mean([g[0] for g in good]),
                                                     mean([b[0] for b in bad]))]
for i in range(len((good or bad or [(0, [])])[0][1])):
    g, b = mean([x[1][i] for x in good]), mean([x[1][i] for x in bad])
    if g > .05 or b > .05:
        out.append("counter %d per second: good %.1f bad %.1f" % (i, g, b))
print("\n".join(out))
log.write("\n".join(out) + "\n")
