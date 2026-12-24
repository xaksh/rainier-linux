#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""q5-tone.py - the M1.2c-6 "hear it" test.

Streams a sine tone through the rainier-q20-classic card:
  FE MultiMedia1 (hw:0,0) -> Q6 audio DSP -> AFE SLIMBUS_0_RX ->
  SLIMbus BAM -> WCD9310 tabla_rx1 -> LINEOUT2/4 -> external amp -> speaker.

The speaker amp (PM GPIO 18) follows the speaker path automatically (the
machine driver's DAPM hold, bb2droid 0089).  This script switches the DSP
route and the codec's speaker path on, sets the levels, streams, and puts
the levels back to their quietest.  Control names and values are those of
bb2droid's mixer_paths.xml ("speaker"), used on a Q20 with the same codec.

Run on the handset:  python3 /root/q5-tone.py [lineout] [seconds] [freq] [digital]
  lineout  0..8, default 4     (LINEOUT2/4 Volume: 0 = quietest; the kernel
                                caps it at 8, where BB10 has it; bb2droid 6)
  seconds  default 4
  freq     Hz, default 1000
  digital  0..84, default 64   (RX5 Digital Volume in 1 dB steps, 84 = 0 dB,
                                capped there by the kernel; bb2droid 74)

Needs only python3 + libasound2 (both on the Rainier rootfs) - no
alsa-utils, no compilation.  Struct layouts follow
include/uapi/sound/asound.h of the running kernel (7.3.8).
"""
import array
import ctypes
import math
import sys

RATE = 48000
SND_PCM_STREAM_PLAYBACK = 0
SND_PCM_ACCESS_RW_INTERLEAVED = 3
SND_PCM_FORMAT_S16_LE = 2
EPIPE = -32
EAGAIN = -11
EBUSY = -16

lib = ctypes.CDLL("libasound.so.2")
lib.snd_strerror.restype = ctypes.c_char_p


def check(rc, what):
    if rc < 0:
        msg = lib.snd_strerror(rc)
        sys.exit("ERROR: %s: %d (%s)" % (what, rc, msg.decode() if msg else "?"))


class ElemId(ctypes.Structure):
    _fields_ = [("numid", ctypes.c_uint), ("iface", ctypes.c_uint),
                ("device", ctypes.c_uint), ("subdevice", ctypes.c_uint),
                ("name", ctypes.c_char * 44), ("index", ctypes.c_uint)]


class ElemList(ctypes.Structure):
    _fields_ = [("offset", ctypes.c_uint), ("space", ctypes.c_uint),
                ("used", ctypes.c_uint), ("count", ctypes.c_uint),
                ("pids", ctypes.POINTER(ElemId)),
                ("reserved", ctypes.c_char * 50)]


class ElemValue(ctypes.Structure):
    # Layout per uapi/sound/asound.h struct snd_ctl_elem_value:
    #   id (64 B) | indirect:1 (u32 bitfield, 4 B @64) | <4 B pad> |
    #   value union (@72) | reserved[128].   sizeof = 712.
    # The value union's widest member is `long long value[64]`, so the C
    # compiler gives the union 8-byte alignment and pads bytes 68..71 - the
    # value starts at offset 72, NOT 68.  On ARMv7 ctypes.c_long is only 4 B,
    # so without this explicit pad ctypes packs value at 68 and every
    # write/read hits the wrong slot: the kernel reads value[0] out of our
    # value[1], which we memset to 0, so the route + gain writes silently
    # land as 0 (Boot #78: fe_sessions stayed 0, LINEOUT gains stayed 0).
    # On x86-64 c_long is 8 B, so ctypes aligns the union to 72 by luck and
    # the bug stays hidden - it only bites on the 32-bit ARM handset.
    _fields_ = [("id", ElemId), ("indirect", ctypes.c_uint),
                ("_align_pad", ctypes.c_uint),
                ("value", ctypes.c_long * 128),
                ("reserved", ctypes.c_char * 128)]


def name_of(eid):
    raw = eid.name
    if not isinstance(raw, bytes):
        raw = bytes(raw)
    return raw.split(b"\x00")[0]


def set_controls(wanted):
    """Write each control and read it back; stop if one is missing or did not
    take the value - a tone without its path or its level proves nothing."""
    ctl = ctypes.c_void_p()
    check(lib.snd_ctl_open(ctypes.byref(ctl), b"hw:0", 0), "snd_ctl_open hw:0")
    ids = (ElemId * 128)()
    lst = ElemList()
    lst.offset, lst.space, lst.used, lst.count = 0, 128, 0, 0
    lst.pids = ids
    check(lib.snd_ctl_elem_list(ctl, ctypes.byref(lst)), "snd_ctl_elem_list")
    have = {name_of(ids[i]): ids[i] for i in range(lst.used)}
    for nm, want in wanted:
        if nm not in have:
            sys.exit("ERROR: no control '%s' - is this kernel older than the "
                     "speaker path?" % nm.decode())
        val = ElemValue()
        ctypes.memset(ctypes.byref(val), 0, ctypes.sizeof(val))
        val.id = have[nm]
        val.value[0] = want
        check(lib.snd_ctl_elem_write(ctl, ctypes.byref(val)),
              "elem_write %s" % nm.decode())
        ctypes.memset(ctypes.byref(val, ElemValue.value.offset), 0,
                      ctypes.sizeof(ctypes.c_long) * 128)
        check(lib.snd_ctl_elem_read(ctl, ctypes.byref(val)),
              "elem_read %s" % nm.decode())
        print("control %-40s -> %d" % (nm.decode(), val.value[0]))
        if val.value[0] != want:
            sys.exit("ERROR: '%s' reads %d after writing %d" %
                     (nm.decode(), val.value[0], want))
    lib.snd_ctl_close(ctl)


def main():
    gain = int(sys.argv[1]) if len(sys.argv) > 1 else 4
    secs = float(sys.argv[2]) if len(sys.argv) > 2 else 4.0
    freq = float(sys.argv[3]) if len(sys.argv) > 3 else 1000.0
    digital = int(sys.argv[4]) if len(sys.argv) > 4 else 64
    if not 0 <= gain <= 8:
        sys.exit("lineout must be 0..8")
    if not 0 <= digital <= 84:
        sys.exit("digital must be 0..84")

    # ---- 1. the DSP route, the codec path and the levels, before the
    # stream, so the amplifier comes up (through DAPM) with them set.
    set_controls([(b"SLIMBUS_0_RX Audio Mixer MultiMedia1", 1),
                  (b"RX5 MIX1 INP1", 5),        # item 5 = "RX1"
                  (b"RX6 DSM MUX", 1),          # item 1 = "DSM_INV"
                  (b"RX5 Digital Volume", digital),
                  (b"LINEOUT2 Volume", gain),
                  (b"LINEOUT4 Volume", gain)])
    try:
        play(secs, freq)
    finally:
        set_controls([(b"LINEOUT2 Volume", 0), (b"LINEOUT4 Volume", 0),
                      (b"RX5 Digital Volume", 0)])
    print("done: %.1f s of %g Hz at lineout %d, digital %d (%+d dB)" %
          (secs, freq, gain, digital, digital - 84))


def play(secs, freq):
    # ---- 2. open the FE PCM and negotiate 48 kHz mono S16_LE
    pcm = ctypes.c_void_p()
    check(lib.snd_pcm_open(ctypes.byref(pcm), b"hw:0,0",
                           SND_PCM_STREAM_PLAYBACK, 0), "snd_pcm_open hw:0,0")
    hw = (ctypes.c_char * 4096)()
    check(lib.snd_pcm_hw_params_any(pcm, hw), "hw_params_any")
    check(lib.snd_pcm_hw_params_set_access(pcm, hw,
                                           SND_PCM_ACCESS_RW_INTERLEAVED),
          "set_access")
    check(lib.snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE),
          "set_format")
    rate = ctypes.c_uint(RATE)
    dirn = ctypes.c_int(0)
    check(lib.snd_pcm_hw_params_set_rate_near(pcm, hw, ctypes.byref(rate),
                                              ctypes.byref(dirn)),
          "set_rate_near")
    check(lib.snd_pcm_hw_params_set_channels(pcm, hw, 1), "set_channels")
    period = ctypes.c_ulong(1024)
    check(lib.snd_pcm_hw_params_set_period_size_near(pcm, hw,
                                                     ctypes.byref(period),
                                                     None), "set_period_near")
    check(lib.snd_pcm_hw_params(pcm, hw), "hw_params apply")
    sw = (ctypes.c_char * 4096)()
    check(lib.snd_pcm_sw_params_current(pcm, sw), "sw_params_current")
    check(lib.snd_pcm_sw_params_set_start_threshold(pcm, sw, period.value),
          "start_threshold")
    check(lib.snd_pcm_sw_params_set_avail_min(pcm, sw, period.value),
          "avail_min")
    check(lib.snd_pcm_sw_params(pcm, sw), "sw_params apply")
    print("PCM hw:0,0: %u Hz mono S16_LE, period %u" %
          (rate.value, period.value))

    # ---- 3. stream the tone
    total = int(RATE * secs)
    amp = int(0.3 * 32767)
    data = array.array("h",
                       (int(amp * math.sin(2 * math.pi * freq * i / RATE))
                        for i in range(total))).tobytes()

    # Explicit prepare, then prime one period into the ring.  The prime
    # write AUTO-STARTS this stream (Boot #78: the trigger ran during the
    # prime write, the DSP acked that RUN, and the primed buffer went out
    # and came back as WRITE_DONE), so an explicit snd_pcm_start after it
    # can legitimately fail - -EPIPE on an empty ring (Boot #78's first
    # try) or -EBADFD when the stream is already RUNNING (Boot #78's
    # second).  Log it and carry on writing either way; the copy path's
    # RUN re-send covers a stream that never started.
    rc_p = lib.snd_pcm_prepare(pcm)
    if rc_p not in (0, EBUSY):
        check(rc_p, "snd_pcm_prepare")
    prime = min(total, period.value)
    rc_w = lib.snd_pcm_writei(pcm, ctypes.c_char_p(data[:prime * 2]), prime)
    if rc_w < 0:
        check(rc_w, "writei prime")
    rc_s = lib.snd_pcm_start(pcm)
    print("prepare %d, prime %d frames, start %d (start errors are ok "
          "once the prime write auto-started)" % (rc_p, rc_w, rc_s))

    written = rc_w
    while written < total:
        n = min(total - written, 8192)
        # S16_LE is 2 bytes per frame: slice the byte array in BYTES while
        # writei counts FRAMES (Boot #77 fed writei a half-size slice and
        # the copy path ran the iov_iter dry mid-call -> -EFAULT).
        rc = lib.snd_pcm_writei(pcm,
                                ctypes.c_char_p(
                                    data[written * 2:(written + n) * 2]),
                                n)
        if rc == EPIPE:
            print("underrun - recovering")
            lib.snd_pcm_recover(pcm, EPIPE, 0)
            continue
        if rc < 0:
            check(rc, "writei")
        written += rc
        if written % (RATE // 2) < 8192:
            print("wrote %d/%d frames" % (written, total))
    lib.snd_pcm_drain(pcm)
    lib.snd_pcm_close(pcm)


if __name__ == "__main__":
    main()