#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""q5-rec.py - record from one of the Q5's microphones.

  AMIC4 or AMIC3 -> ADC -> decimator -> SLIM TX7 -> AFE SLIMBUS_0_TX ->
  Q6 audio DSP -> FE MultiMedia1 (hw:0,0) -> a mono 48 kHz WAV file.

Run on the handset:  python3 /root/q5-rec.py [mic] [seconds] [file] [digital]
  mic      1 = the handset microphone (AMIC4, default), 2 = the second (AMIC3)
  seconds  default 5
  file     default /root/mic.wav
  digital  0..124, default 84  (decimator volume in 1 dB steps, 84 = 0 dB)

Prints the level of every half second, so a silent recording shows at once.
Needs q5-tone.py next to it (its control and ALSA helpers).
"""
import array
import ctypes
import importlib.util
import math
import os
import sys
import wave

spec = importlib.util.spec_from_file_location(
    "q5tone", os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "q5-tone.py"))
q5 = importlib.util.module_from_spec(spec)
spec.loader.exec_module(q5)
lib, check = q5.lib, q5.check

RATE = 48000
SND_PCM_STREAM_CAPTURE = 1
# microphone: (decimator, its input switch's item, SLIM TX7 item, ADC, BB10's gain)
MICS = {1: (b"DEC3", 2, 10, b"ADC4", 2), 2: (b"DEC4", 2, 11, b"ADC3", 3)}


def db(x):
    return 20 * math.log10(x / 32768) if x > 0 else -999.0


def record(secs):
    pcm = ctypes.c_void_p()
    check(lib.snd_pcm_open(ctypes.byref(pcm), b"hw:0,0",
                           SND_PCM_STREAM_CAPTURE, 0), "snd_pcm_open capture")
    hw = (ctypes.c_char * 4096)()
    check(lib.snd_pcm_hw_params_any(pcm, hw), "hw_params_any")
    check(lib.snd_pcm_hw_params_set_access(
        pcm, hw, q5.SND_PCM_ACCESS_RW_INTERLEAVED), "set_access")
    check(lib.snd_pcm_hw_params_set_format(pcm, hw, q5.SND_PCM_FORMAT_S16_LE),
          "set_format")
    check(lib.snd_pcm_hw_params_set_rate(pcm, hw, RATE, 0), "set_rate")
    check(lib.snd_pcm_hw_params_set_channels(pcm, hw, 1), "set_channels")
    check(lib.snd_pcm_hw_params_set_period_size(
        pcm, hw, ctypes.c_ulong(1024), 0), "set_period_size")
    check(lib.snd_pcm_hw_params_set_periods(pcm, hw, 8, 0), "set_periods")
    check(lib.snd_pcm_hw_params(pcm, hw), "hw_params apply")
    check(lib.snd_pcm_prepare(pcm), "prepare")

    total, got, overruns = int(RATE * secs), 0, 0
    data = array.array("h")
    buf = (ctypes.c_int16 * 1024)()
    while got < total:
        n = lib.snd_pcm_readi(pcm, buf, ctypes.c_ulong(1024))
        if n == q5.EPIPE:
            overruns += 1
            check(lib.snd_pcm_prepare(pcm), "prepare after an overrun")
            continue
        check(n, "readi")
        data.extend(buf[:n])
        got += n
    lib.snd_pcm_close(pcm)
    print("recorded %d frames, %d overrun(s)" % (got, overruns))
    return data


def main():
    a = sys.argv[1:]
    mic = int(a[0]) if len(a) > 0 else 1
    secs = float(a[1]) if len(a) > 1 else 5.0
    path = a[2] if len(a) > 2 else "/root/mic.wav"
    digital = int(a[3]) if len(a) > 3 else 84
    if mic not in MICS or not 0 <= digital <= 124:
        sys.exit(__doc__)
    lib.snd_pcm_readi.restype = ctypes.c_long
    dec, item, tx7, adc, gain = MICS[mic]
    q5.set_controls([(b"MultiMedia1 Mixer SLIM_0_TX", 1),
                     (dec + b" MUX", item), (b"SLIM TX7 MUX", tx7),
                     (adc + b" Volume", gain), (dec + b" Volume", digital)])
    try:
        data = record(secs)
    finally:
        q5.set_controls([(dec + b" Volume", 0), (adc + b" Volume", 0),
                         (b"SLIM TX7 MUX", 0), (dec + b" MUX", 0)])
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(data.tobytes())
    half = RATE // 2
    for i in range(0, len(data), half):
        part = data[i:i + half]
        mean = sum(part) / len(part)
        rms = math.sqrt(sum((x - mean) ** 2 for x in part) / len(part))
        print("%5.1f s  rms %6.1f dB  peak %6.1f dB  mean %6.0f  distinct %d" %
              (i / RATE, db(rms), db(max(abs(x) for x in part)), mean,
               len(set(part))))
    print("saved %s" % path)


if __name__ == "__main__":
    main()
