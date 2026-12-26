# Rainier — Internal Audio Roadmap: WCD9310 over SLIMbus to speaker + mic

SPDX-License-Identifier: MIT

Snapshot 2026-12-16 (after Boot #49 / M1.2c-2). Evidence tags: **VERIFIED**
(measured or seen on the Q5), **INFERRED** (from bb2droid / CAF sources),
**HYPOTHESIS** (untested). All AGENTS.md hard safety rules apply to every
item. Reference material lives (gitignored) under `artifacts/upstream/`:
the full bb2droid checkout (`artifacts/upstream/bb2droid/`) and the standalone
MSM8960 SLIMbus controller (`artifacts/upstream/slim-msm-ctrl.c`).

---

## 1. Where we are

The SLIMbus **control path** is proven on the Q5 (Boots #43–#49, kernels
#46–#54):

| Milestone | Boot | What it proved |
|---|---|---|
| M1.1 | #43 | audio cold state: PLL4 unvoted, framer gated, codec rail L25 on |
| M1.2a | #45 | LPASS bring-up: PLL4 vote, SLIMbus core clock 24.576 MHz, framer wake |
| M1.2b | #46 | first-ever WCD9310 `REPORT_PRESENT` on the Q5 |
| M1.2c-1 | #48 | MSM8960 SLIMbus manager registered with the mainline `drivers/slimbus` core; codec enumerated (laddr 0x00 / 0x01) |
| M1.2c-2 | #49 | full REQUEST_VALUE/REPLY_VALUE transaction; WCD9310 answers **ID bytes `02 00 00 01`, version 2 = Tabla** |

So the AP is the SLIMbus manager, the codec is enumerated and register-readable,
and the messaging path works. **No audio has moved yet** — no sound card, no DSP
interaction, no speaker or mic.

**Update 2026-12-18 (after M1.2c-5b + the 5c/5d build):** the DSP path is now
live up to the sound card. The `apr_audio_svc` channel is adopted and the Q6
answers `ADSP_GET_VERSION` (Boots #55/#56); the ASM/AFE/ADM/RTAC service clients
are backported and register clean (Boot #58, kernel #62); the WCD9310 binds as
an ASoC component (Boot #52). **M1.2c-5c+5d is written + built (Boot #59
pending):** the machine driver / Q6 DAI + osr_clk / front-end PCM / routing
component / codec speaker-path extension (5c) and the SLIMbus satellite protocol
+ channel machinery + RX pump (5d) — see `docs/todo.md` for the full log. The
one open HYPOTHESIS Boot #59 settles is the PGD's Q5 enumeration address.
M1.2c-6 (speaker-amp GPIO + speaker + mic) is next.

**Update 2026-12-24 (the speaker WORKS on the Q5).** Heard and confirmed clean
on kernel #8; see "Speaker bring-up findings" at the end of this page. The
card registers (Boot #65, VERIFIED). Boots #66-#78 were not logged in
`docs/todo.md` at the time; what is known of them comes from comments in the
code:

| Boot | Finding (source: code comments) |
|---|---|
| #71 | PGD writes never reached the codec: SLIMbus message format was wrong; fixed in `rainier_slim_ctrl.c` |
| #73 | the framer refused a reconfiguration message, probably because a received one was still waiting; now sent again up to 4 times |
| #75 | the DSP runs the port but never acknowledges `RUN`; the first `WRITE_DONE` now counts as the start |
| #76 | an unanswered `RUN` has to be sent again |
| #77 | ASoC's `copy()` counts bytes, not frames |
| #78 | the stream ran through the DSP, but silently: the test script's control writes all landed as 0 (wrong structure layout), so neither the route nor the gain was ever set |

A review on 2026-12-24 found what else kept the speaker silent, all fixed since
and all **INFERRED** (from the CAF driver and bb2droid) until a boot proves it:

1. The codec driver had no signal path between its SLIMbus port and LINEOUT2/4
   (no RX5 interpolator, no DSM mux, no DAC or PA switching) and never brought
   the codec's bias and clock up.
2. LINEOUT volume is inverted in the register, so the "lowest" value set at boot
   was the loudest one. The controls now count up from quietest, and the kernel
   caps them at bb2droid's levels (LINEOUT 8, RX5 digital 84 = 0 dB).
3. Sample buffers were not flushed from the CPU caches before the DSP read them.
4. The stream started before the DSP had the first buffer, and the DSP port was
   closed after the codec removed its SLIMbus channel instead of before.

The DSP service files (`q6asm`, `q6afe`, `q6adm`) and the SLIMbus channel and
satellite code were compared function by function with the CAF source: no
differences that change behaviour were found. Test: `scripts/q5-audio-test.sh`
(see `docs/HOST-COMMANDS.md`). The microphones work too since
kernel #9: see "Microphone bring-up findings".

## 2. The audio architecture — and why it runs through the DSP

```
CPU PCM ──APR/ASM──▶ Q6 audio DSP ──AFE port SLIMBUS_0_RX (0x4000)──▶ SLIMbus BAM ──▶ WCD9310 tabla_rx1
                                                                                       ──▶ LINEOUT2/4 ──▶ ext amp ──▶ speaker
mic:   speaker ──▶ WCD9310 ──▶ SLIMBUS_0_TX ──▶ DSP ──▶ CPU
```

Evidence (bb2droid, **VERIFIED on a real Q20** — same SoC family, same RAM-only
handoff model as the Q5; its `docs/status.md` records kernel-side test tones at
16/48 kHz and mic capture observed on-device):

- **Patch 0074** (`qdsp6v2: APR over the channel BB10 left open`): *"BB10 loads
  the audio DSP and leaves it running through the handoff, with the
  shared-memory channel `apr_audio_svc` OPENED on both sides."* bb2droid
  **adopts** that channel — `apr.c` never loads a DSP image (no `pil_get`), never
  writes the applications processor's SMSM state word (which the modem watches),
  and drops `dsp_debug.c` (its device can write the DSP's NMI). **No DSP firmware
  bring-up is needed** — the hardest part of Qualcomm audio is off the table.
- **Patch 0065** (`slimbus: msm: no BAM, no answer to the satellite`): *"the
  DSP's pipes are on that BAM"* — the audio data pipes live on the SLIMbus BAM,
  which bb2droid's controller deliberately does **not** reset (it reads received
  messages from the manager's registers instead). The AFE ports
  (`SLIMBUS_0_RX/TX`) are configured by the DSP's `q6afe` service.

**Minimal-vs-DSP verdict.** The audio data path is **DSP-owned**: the DSP's pipes
sit on the SLIMbus BAM and the AFE ports are DSP-service-controlled. There is no
non-DSP reference anywhere in bb2droid. A "minimal" CPU↔codec-only path would
mean reimplementing the DSP's role (own SLIMbus pipes + configure codec ports +
clock sync) — unproven research, not a port. **The DSP path is the road**, and the
"adopt, don't load" design removes its single hardest step.

## 3. Port-vs-rewrite map

| Component | bb2droid source (Linux 3.4 CAF) | Verdict for mainline 7.3.8 |
|---|---|---|
| SLIMbus controller | `drivers/slimbus/slim-msm-ctrl.c` | ✅ **Done** (M1.2a/b/c → `kernel/rainier_slim_ctrl.c`). Needs a *satellite-protocol* extension later (patches 0073/0088) so the DSP's channel requests get served |
| Codec detection / ID read | `arch/arm/mach-msm/board-q20-audio.c` | ✅ **Done** (M1.2b/c) |
| WCD9310 codec driver | `drivers/mfd/wcd9xxx-core.c` + `sound/soc/codecs/wcd9310.c` (~9000 lines) | **Port** — big but mechanical. Decision (scoping spike inside M1.2c-4): reuse mainline `wcd9xxx` core vs. port the CAF stack vs. a minimal driver. Mainline has **no** `wcd9310` (INFERRED from ROADMAP; only WCD9335/934x) |
| DSP transport (adopt channel) | `arch/arm/mach-msm/qdsp6v2/apr_tal_q20.c` (545 lines) | **Port** — self-contained; the key "adopt don't load" piece |
| APR core + service clients | `apr.c`, `apr_v1.c`, `q6core.c`, `q6asm.c`, `q6afe.c`, `q6adm.c`, `msm-pcm-dsp.c`, `msm-dai-q6.c` | **Backport** — the big risk. Mainline's `sound/soc/qcom/qdsp6` targets *newer* APRv2/q6apk SoCs; the 8960's Q6 is APRv1/q6v2, so mainline's stack will not bind. Legacy MSM SMEM/SMD infra is **not** in mainline — VERIFIED against the pinned 7.3.8 tree (2026-12-16): no `smem_get_entry`, no SMD channel structs |
| Machine driver | `sound/soc/msm/q20-classic.c` (313 lines) | **Port/adapt** — small, but depends on the DSP stack |
| Speaker amp | switch in `board-q20-audio.c` | **Open even upstream** — "refuses until its pin is given". The Q5 amp GPIO must be identified (BB10 audio HAL config or a live trace) |

## 4. Milestones

### M1.2c-3 — DSP-adoption spike (validate the existential risk first)
**Goal:** prove the Q5's BB10 left the audio DSP reachable, and that the 3.4→7.3.8
backport is tractable — *before* any big investment.
**Work:** backport the minimal APR path (§5), adopt the `apr_audio_svc` channel,
ask the DSP core service for its version — "nothing else."
**Deliverable (one boot):** dmesg shows the channel found + adopted (state OPENED
on both sides, stale QNX packets dropped) and the DSP's version printed.
**Risk:** medium-high (backport depth, §6) but **read-mostly and safe** — never
loads/stops/restarts the DSP, never touches the modem, stops permanently on any
framing doubt. High information value either way: a failure here means internal
audio is blocked and we reassess (§6).

### M1.2c-4 — WCD9310 codec driver → ALSA component
**Goal:** the codec binds to the enumerated `217:60:1:0` and exposes controls/DAPM.
**Work:** port `wcd9xxx` core + `wcd9310.c` to mainline ASoC (the 3.4→7.3.8 ASoC
API drift is the main cost: `snd_soc_codec`→`snd_soc_component`, regmap, DAPM).
Start with a scoping spike on driver-reuse strategy.
**Deliverable:** codec appears in ALSA as a component with readable controls. No
audio yet (no card/DSP path).
**Risk:** large code, low hardware risk (codec already enumerated + readable).

### M1.2c-5 — Audio path + machine driver
**Goal:** a sound card registers and playback/capture streams reach the DSP.
**Work:** backport `q6asm`/`q6afe`/`q6adm` + `msm-pcm-dsp`/`msm-dai-q6`; port
`q20-classic.c`; add satellite-protocol support to `rainier_slim_ctrl.c`.
**Deliverable:** sound card present; a PCM stream is set up through the DSP to the
codec's SLIMbus RX port (test tone may be audible here or in M1.2c-6).
**Risk:** high — this is most of the DSP stack; the spike (M1.2c-3) exists to
bound it first.

### M1.2c-6 — Speaker + mic (the "hear it" milestone)
**Goal:** audible test tone from the speaker; speech captured from the handset mic.
**Work:** identify + enable the Q5 speaker-amp GPIO (board adaptation); play a
test tone (bb2droid proved 16/48 kHz on-device); capture from the mic (patches
0094/0095). Check Q5 rail/pin deltas vs. Q20 (codec reset PM GPIO 34 already
verified working on the Q5).
**Deliverable:** sound from the speaker + a mic recording.

## 5. M1.2c-3 spike scope — exactly what to backport

From `apr_tal_q20.c` (patch 0074) and its integration points:

**Backport (the minimal APR path):**
1. `apr_tal_q20.c` (545 lines) — the transport: finds + adopts the
   `apr_audio_svc` channel via SMEM, moves packets, kicks the LPASS via APCS IPC
   bit 15, takes `INT_ADSP_A11` (SPI 90). Adapt ioremap/IRQ/SMEM access to 7.3.8.
2. APR core — `apr.c` + `apr_v1.c` + `apr.h`/`apr_tal.h`: packet framing, service
   registration, `apr_send_pkt()`, `apr_set_q6_state()`. Carry bb2droid's
   `apr.c` change so the DSP image is **never** loaded (returns `-ENODEV`).
   *Mainline note (VERIFIED 2026-12-16):* mainline ships `drivers/soc/qcom/apr.c`
   (with `apr_send_pkt`) + `sound/soc/qcom/qdsp6/q6{core,asm,afe,adm}.c`, but for
   newer APRv2/q6apk SoCs — its `q6core.c` has **no** ADSP version query and its
   APR has **no** pluggable transport for the 8960's adopt-a-channel model. So
   backport bb2droid's 3.4 path; cherry-pick from mainline only where the
   protocol matches.
3. `q6core.c` — `core_get_adsp_version()` (ADSP_GET_VERSION to the CORE service)
   plus the one-line "set the flag before sending" fix (the answer can arrive
   before `apr_send_pkt()` returns).
4. SMEM access + SMD structs — `smem_get_entry()`, the SMEM item IDs
   (channel table #13, half-channel + FIFO items), and `smd_private.h`'s
   `struct smd_half_channel` / `struct smd_alloc_elm` + constants. **The linchpin
   — VERIFIED against the pinned 7.3.8 tree (2026-12-16):** mainline has **no**
   legacy `smem_get_entry()` and **no** SMD channel structs; it carries a newer,
   different-API `drivers/soc/qcom/smem.c` (RPMH-class SoCs). Backport the
   minimal legacy SMEM item reader (self-contained), not any SMD state machine —
   and check whether the new `smem.c` can expose the raw SMEM region as a shortcut.
5. Register/IRQ definitions — APCS IPC (`MSM_APCS_GCC_BASE + 0x8`) and
   `INT_ADSP_A11` (SPI 90). SoC-level (MSM8960), so they should match the Q20's
   `devices-8960.c`, but confirm against the Q5 DTS before writing.
6. Rainier board glue — a small init (like `rainier_slim_ctrl.c`'s probe, behind a
   boot knob) that calls `q20_apr_attach()` then `core_get_adsp_version()`. This
   is Rainier-specific, **not** a direct port of the 3.4 `board-q20-audio.c`.

**Deliberately NOT backported for the spike:** `q6asm`/`q6afe`/`q6adm`,
`msm-pcm-dsp`/`msm-dai-q6`, the `smd.c` state machine, DSP firmware/PIL, voice
services (MVM/CVS/CVP/VSM/VPM), `dsp_debug.c` (DSP NMI write), the modem path.

**Safety invariants carried over from bb2droid:** only CORE/AFE/ASM/ADM services
may send; voice/test/modem refused; SMSM never written; stop permanently on
framing loss or a channel that is no longer OPENED.

## 6. Risks + fallback

1. **Backport depth (the big unknown) — now partly bounded.** VERIFIED against
   the pinned tree (2026-12-16): mainline carries a modern QCom stack (`apr.c`,
   `q6asm/afe/adm/core`, a new `smem.c`, `smsm.c`) but **not** the 8960's legacy
   pieces — no `smem_get_entry`, no SMD channel structs, no ADSP version query,
   no APR transport for the adopt-a-SMEM-channel model. M1.2c-3 therefore
   backports bb2droid's 3.4 minimal path (transport + SMEM reader + SMD structs +
   version query). If that backports cleanly, M1.2c-5 is bounded; if it turns
   into a rabbit hole, stop.
2. **Q5 BB10 DSP state is an assumption.** bb2droid proves it on the Q20; the Q5
   runs the same BB10 10.3.3.3216, so the `apr_audio_svc` channel *should* be
   left open — the spike verifies it (`q20_apr_find`).
3. **Speaker-amp GPIO is unresolved even upstream** — needs Q5 board tracing.
4. **Q5 ≠ Q20 board** — rails/pins differ (see the rail-delta findings); codec
   reset (PM GPIO 34) is verified on the Q5, but the amp and any rail deltas
   need checking in M1.2c-6.
5. **Fallback if the DSP path proves intractable:** BT A2DP (userspace, hci0
   works today) — but that is not *internal* audio. The M1.2c-3 spike is what
   tells us whether internal audio is worth pursuing past that point.

## 7. Evidence sources

- bb2droid patch series: `artifacts/upstream/bb2droid/kernel/msm8960/patches/`
  — audio cluster 0065–0099 (SLIMbus, codec, DSP, speaker card, mic) + 0125–0128
  (CS-Voice). Key reads: 0065 (controller/no-BAM), 0066 (codec detection),
  0074 (APR adopt-don't-load), 0075 (speaker card topology).
- bb2droid `docs/status.md` — audio rows (kernel-side speaker/mic VERIFIED on a
  real Q20; earpiece partly via the voice path; headset jack not working).
- Q5 ground truth: Boots #43–#49 dmesg under `artifacts/rainier-sysadmin/`;
  `kernel/rainier_slim_ctrl.c` (M1.2c-1/c-2); `docs/todo.md` (milestone log).
- Mainline 7.3.8 pinned tree (WSL `~/.cache/rainier-linux/linux-7.3.8/`), checked
  2026-12-16 for the SMEM/SMD/APR/q6core inventory quoted in §3/§5/§6.

## Speaker bring-up findings, 2026-12-24

- **VERIFIED (BB10 files `libacdb_oem_lib-r094.so`, `libcsd_oem_lib-r094.so`):** BB10's
  Q5 loudspeaker device (99; alerts 69) uses codec path `0x13104`: RX5 -> LINEOUT2 and
  RX6 -> LINEOUT4, final LINEOUT field 4 (our "8"), with PM GPIO 18 as the amplifier
  enable. BB10 sends it on AFE port `0x4004`; Linux uses `0x4000`. A second switch,
  PM GPIO 19, belongs to path `0x12100` (LINEOUT1), not the loudspeaker.
- **VERIFIED (on-device):** the 12.288 MHz MCLK pin (TLMM 59) toggles during a stream only,
  and PM GPIO 18 reads back high while a tone plays.
- **VERIFIED (on-device):** the codec port must be opened with MCLK *and* the RX5/RX6
  clocks running. Otherwise it stays in overflow for the whole stream and takes no
  samples. With both clocks on first: no overflow mid-stream in 4 of 4 runs; with
  either missing: overflow in every run.
- **VERIFIED (owner's ears):** the owner heard three tones from the Q5's speaker on the test
  build, in the session where three of the four tones ran with the fix (INFERRED match).
- **VERIFIED (on-device, kernel #8, fix built in):** four tones at LINEOUT 2, 5, 8 and 8
  (the last for 10 s) ran without errors. The port has no overflow mid-stream or just
  before the path powers down. The overflow logged at the port's close appears only after
  the clocks stop, so it is not a loss of samples during playback.
- **VERIFIED (owner's ears, kernel #8):** "no crackle no distortion super clean".

## Microphone bring-up findings, 2026-12-24

Record with `scripts/q5-rec.py [1|2] [seconds] [file]` (kernel #9 or later).

- **VERIFIED (BB10 file `libacdb_oem_lib-r094.so`):** the Q5 has two analog microphone
  paths. `0x20103` uses ADC4 at gain 2 (12 dB) with MIC BIAS2, and `0x20102` uses ADC3 at
  gain 3 (18 dB) with MIC BIAS3. Both biases sit on CFILT3 (value 0x90) with LDO_H on.
  This is the BlackBerry Classic's wiring.
- **INFERRED (bb2droid 0094/0095, borne out by the recordings):** ADC4 -> DEC3 and
  ADC3 -> DEC4, then SLIM TX7 = codec port 6 = SLIMbus channel 134 -> AFE port 0x4001.
- **VERIFIED (on-device, kernel #9):** both microphones record speech at 48 kHz mono:
  about -66 dB rms in a quiet room, peaks near -19 dB while the owner talked. No overruns,
  no SLIMbus port errors, and no steps at the buffer edges.
- **VERIFIED (on-device):** playback and capture run together. A 1000 Hz tone from the Q5's
  speaker came back through the microphone at 1000 Hz, second harmonic 43 dB down.
- **VERIFIED (on-device):** a reader stopped for one second gets one overrun and then
  carries on recording.
- **VERIFIED (owner's ears, both recordings):** "crisp clear".
- **Default: microphone 1** (AMIC4). It carries more of the 1-3.4 kHz speech range (12 dB
  below the total, against 18 dB for microphone 2), from two different stretches of talk,
  so this is a preference and not a measured ranking. `q5-rec.py 2` picks the other one.
- **UNKNOWN:** where on the phone each microphone sits, and the LDO_H voltage BB10 uses
  (2.35 V here is bb2droid's value for the Classic).

## Sound for ordinary programs, 2026-12-24

`rootfs-overlay/etc/asound.conf` makes the speaker and microphone 1 the ALSA defaults, and
`q5-sound init` (run by `rainier-boot.sh`) sets the mixer at startup. On the phone: `play NAME`,
`rec [SECONDS]`, `vol [0-100]` (links to `q5-sound` in `/usr/local/bin`). One program can play and
one can record at a time.

- **VERIFIED (on-device, same boot, `use_irq` 1 and 0):** the SLIMbus manager's messages must be
  taken by interrupt (SPI 33). With the 5 ms poll, closing playback during a recording while codec
  registers were being read hung the DSP's AFE service until the next BB10 boot (first or second
  try); with the interrupt, 9 of 9 closes in that boot worked. INFERRED: the manager holds one
  message, and the DSP's channel request was lost while a register reply waited there.
- **VERIFIED (on-device):** BB10 leaves framer interrupts (0x0b) and interface interrupts (0x3)
  enabled. They must be off before the manager's interrupt is requested. Kernel #10 did not do
  that and hung at startup, INFERRED from this (as bb2droid's patches 0083/0084 describe). The
  handler now also switches itself off after 1000 idle runs, and the driver polls again.
- **VERIFIED (on-device, kernel #12):** the front end must wait for the DSP's EOS answer before the
  back end stops. Otherwise closing waits 5 s for an answer that never comes.
- **VERIFIED (owner, kernel #12):** `play`, `rec` and `vol` typed on the Q5's own screen: "everything works".

## Internet radio and the Wi-Fi gaps, 2026-12-25 (kernel #13)

`radio` lists six stations, `radio jazz` plays one, `radio stop` ends it from any window; an http
address of an MP3 stream works too (AAC does not). It is part of `q5-sound` and decodes with
libmpg123, which libsndfile already brings. It fills 4 s before playing and reconnects by itself.
Only one station plays at a time.

- **VERIFIED (on-device):** Radio Paradise ran through the speaker driver over Wi-Fi for 1:37
  without a gap, then stopped for roughly 45 s and came back by itself. UNKNOWN: how it sounded;
  the owner heard it but was not asked again about quality.
- **VERIFIED (on-device, muted):** `radio stop`, and a second station replacing the first.
- With the screen off, `q5-pwrkeyd` turns Wi-Fi off after 5 minutes, which ends the music.
- SomaFM answered 403 to the phone, so it is not in the list.

**Wi-Fi gaps (OPEN).** wlan0 stays associated at about -34 dBm, but for 3 s to more than 20 s at a
time (once about 45 s for the stream) no unicast frame arrives, not even ping or ARP replies from
the router. This is not the SDIO halt: no kernel message, and the watchdog did not fire.

- **VERIFIED:** during a gap the phone still queues frames (tx count rises), the odd broadcast
  arrives and `brcmf_oob_intr` still counts, slowly. `tx failed` rose from 1 to 49 in the session.
  The router dropped the phone once for "inactivity" (reason 4).
- **VERIFIED:** gaps occur with power save on and off, and one continued with Bluetooth down
  (`hciconfig hci0 down`).
- **HYPOTHESIS:** the phone's frames do not reach the router during a gap (fits `tx failed` and
  "inactivity").

Follow-up for half an hour, over USB, nothing played aloud:

- **VERIFIED:** the gaps come in spells. In 10 minutes: 19 gaps, 14 % of the time dark, longest
  17 s. A few minutes later: no bad second in 9 minutes of counting, muted radio traffic included. Nothing
  on the phone was changed for good in between.
- **VERIFIED:** re-joining (SIGHUP to wpa_supplicant) does not help. The link came back 4.1 to
  13.6 s after it, against 1.5 to 2.6 s when left alone (4 and 3 gaps); re-joining takes 4 s itself.
- **VERIFIED:** transmit power makes no difference. 31 and 10 dBm in turns, 2 min each: 4.8 % and
  4.7 % lost, in the same minutes.
- In bad spells the receive rate falls from 72 to 6-20 Mbit/s and frames go unacknowledged, at an
  unchanged -35 dBm. No other network seen is on the same channel (20 MHz).
- The firmware answers read-only queries through nl80211 (vendor 0x001018, command 1). It reports a
  noise level near -60 dBm even in good minutes; UNKNOWN whether that value is calibrated.
- **HYPOTHESIS:** radio interference at 2.4 GHz near the phone (the USB cable and PC included).
  Not proven; no bad spell has been caught with the counters running yet.
- The board file says this phone has no 5 GHz radio, so moving to 5 GHz is not an option.
- **VERIFIED:** the older SDIO halt also struck once, the first since this start (status
  0x200, `RXHEADER FAILED: -70`). `wifi-watchdog` restored the network about 2 minutes later.
  HYPOTHESIS: my test caused it: it read about 2 KiB of firmware counters every second, and two
  copies ran at once around then. `scripts/q5-wifi-watch.py` now reads them once a minute and in
  bad seconds only, one copy at a time.
- After that reset two `wpa_supplicant` run: `sdio-reset` calls `wifi-up`, which starts a second one
  while the first is still there. UNKNOWN whether that does harm.

A bad spell caught by the watcher, 4 minutes or longer:

- **VERIFIED (counts), INFERRED (names: version 7 has no public header here; the order fits the
  known one and the numbers agree with each other):** per second, good against bad

  | counter | good | bad |
  |---|---|---|
  | 85, router beacons heard | 9.8 | 9.8 |
  | 0, frames the phone sends | 14.0 | 13.3 |
  | 74 / 50, router asks to send / phone says go ahead | 0.4 / 0.4 | 194 / 194 |
  | 71, data frames received from the router | 10.1 | 0.5 |
  | 68 / 69, bad frame headers / false starts | 36 / 1014 | 200 / 5218 |

  So beacons (slow, sturdy) and the phone's own frames get through, and the router's data does not.
  This replaces the HYPOTHESIS above that the phone's frames do not reach the router.
- **VERIFIED:** a full reset of the Wi-Fi chip with a firmware reload (`sdio-reset`, 3 minutes in) did not
  end the spell. INFERRED: the cause is outside the chip's state: surroundings, position or router.
- The spell began 4 s after the power key turned the screen off. The earlier spells had
  the screen on. HYPOTHESIS: handling the phone matters, or where it lies.
- Power save on/off again made no clear difference. The firmware refused 802.11b only (gmode 0) but
  accepted 802.11n off (`nmode` 0); that was not measured, since re-joining lost the address.
- INFERRED: DHCP answers are lost in the same way, which may be the old slow-address problem.
- Next, with the phone in hand: 2 to 3 m away from router and PC; unplugged; another router channel;
  another 2.4 GHz device in the same spot; 802.11n off in a bad spell.
