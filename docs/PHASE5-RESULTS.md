# Phase 5 results

Status 2026-11-29: **version 0.5.0 built, tested off the device, installed on
the Move and reported good in live use.**

## What is in the build

| Path | Stages, in order (all optional unless noted) |
|---|---|
| Microphone | noise removal (RNNoise 0.2) → gain → 3-band EQ → compressor → codec filter → **limiter, always on** |
| Incoming | noise removal → automatic gain → gain → 3-band EQ → compressor → limiter |

- Everything is off until turned on. Settings are under **Audio** in the menu.
- **Sidetone:** the audio exactly as the node gets it, in headphones or line out
  only. Off by default; turning it on shows a feedback warning. It closes at once
  when the built-in speaker comes into use and opens after 750 ms of steady
  headphones.
- **TX quiet** (on by default): the node is silenced while you transmit on the
  built-in speaker.
- **+ and -:** incoming volume. **Background cut:** 0 to 40 dB (was on or off).
- **Knobs:** touch to hear, turn to set. On audio screens they follow the screen,
  top to bottom; elsewhere: volume, mic gain, sidetone level, background cut, cue
  level, mic noise removal, incoming noise removal, mic compressor.
- Statistics gained engine load and longest pass.

## Verified off the device

| Check | Result |
|---|---|
| Host tests, macOS and Linux, ASan/UBSan | pass (the UI test runs on macOS only) |
| Local ASL3 nodes (`tests/net/run.py`) | 114 checks, 0 failures |
| ARM64 build | glibc 2.34 or newer (Move has 2.35) |
| Install | Movestar was not loaded; files on the Move match the build |

Measured through the test node (SLIN16):

| Setting | At the node or speaker |
|---|---|
| Microphone gain +12 dB | +12.00 dB |
| Equalizer, -12 dB at 700 Hz | -12.00 dB |
| Compressor, -40 dB threshold, 4:1 | -19.8 dB on a loud tone (about -21 expected) |
| Every microphone control at maximum | peak -5.00 dBFS |
| Noise removal, steady noise | gone (below one step) |
| Incoming gain -12 dB, volume -20 dB | -12.00 dB, -20.00 dB |
| Automatic gain, target -30 | -27.8 dBFS after a few seconds |
| Incoming limiter at -10 | -10.0 dBFS |
| Sidetone delay | 26 ms; 56-59 ms with microphone noise removal |
| Another user talking while we transmit | reaches us on app_rpt; silenced on the speaker, heard with the option off |

On speech with added noise (offline, synthetic voices), noise removal kept the
speech level within 1.6 dB and lowered the pauses by 22 to 29 dB.

## Cost on the Move
Each stage timed alone on the device, as a share of one core for continuous
audio:

| Stage | Share |
|---|---|
| Noise removal, per direction | 8.6% (3.8% on silence) |
| Opus encode and decode | 3.2% |
| Limiter at 48 kHz (incoming option, or Opus transmit) | about 1.8% |
| Each resampler | 0.35 to 0.67% |
| EQ, compressor, automatic gain | under 1% each |

Everything on at once should stay under 30% of one core. The longest single
step is noise removal, about 1.3 ms for a 10 ms frame. The running total is on
the statistics screen and in the log after each call (see Live results).

## RNNoise
Release 0.2 from Xiph's GitHub, checksum pinned in `scripts/deps.sh`. The archive
omits a header its own files include; `third_party/rnnoise/os_support.h` supplies
it. It adds about 1.5 MB to the module and 30 ms of delay where switched on.

## Differences from the plan
- The incoming limiter and automatic gain are offered for incoming audio only.
- The sidetone gate lives in the DSP; the UI reports the jack state.
- The microphone level trim for line in is still unmeasured; use mic gain.

## Live results
"Everything looks good", after a long conversation on node 506317 with good audio
reports.

From the Move's log for that call (about 15.5 minutes, mu-law):

| Measure | Value |
|---|---|
| Engine load | average 7.0%, busiest 2 s 16.7% of one core |
| Longest engine pass | 5.5 ms |
| Audio frames sent / received | 18541 / 11397 |
| Received frames concealed / late / skipped | 33 (0.3%) / 0 / 0 |
| Packets resent | 0 |

Settings saved at the end of the session: microphone noise removal, EQ and
compressor on; incoming compressor and limiter (-3) on; incoming noise removal
and automatic gain off; sidetone on. The log does not show when each was turned
on, and the load with every stage on has not been measured on the Move.

## Live checklist
The report above did not go item by item, so the boxes are left unticked.

- [ ] Version 0.5.0.
- [ ] + and - change the volume; are they the intended buttons?
- [ ] Knobs: touch speaks, turn adjusts, on the home screen and an audio screen.
- [ ] Mic noise removal, gain, EQ, compressor as heard remotely.
- [ ] Incoming noise removal, automatic gain, EQ, compressor, limiter.
- [ ] No dropouts with everything on, parked and with a set playing; load figure.
- [ ] Sidetone in headphones: level and delay acceptable; muted on the speaker;
      unplugging while on announces the mute.
- [ ] Sidetone with a line-out cable, and headphones present at power-on.
- [ ] TX quiet on the speaker when someone talks over you.
- [ ] Settings kept after quitting.
- [ ] Talking, receiving and background as before.
