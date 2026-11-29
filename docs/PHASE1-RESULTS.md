# Phase 1 results

Status 2026-11-29: **live tests passed: both nodes, two-way audio on 506318,
background receive, clean disconnect on quit. Exit check met. Still open: latch
release on Back, level and quality detail, wrong password, a long session.**

## What is in the build
- App login and IAX2 call, mu-law only.
- 44.1 kHz <-> 8 kHz polyphase resampling, nothing from 4 kHz up.
- The fixed -5 dBFS transmit limiter, last before the encoder.
- 80 ms receive buffer.
- Push-to-talk on Play (latching) and the bottom pads (momentary), each
  configurable; key-up and unkey tones that are never transmitted.
- Forced release (three low beeps) after 180 s, in the background, if the UI
  stalls for 1.5 s, or on losing the link.
- Spoken home menu, favorites from Schwung Manager, one-touch disconnect,
  background listening with duck.

Pulled forward from later phases: cue tones, transmit time-out, auto-release,
background duck.

## Verified off the device

| Check | Result |
|---|---|
| Host tests, macOS and Linux, ASan/UBSan | pass (the UI test runs on macOS only) |
| Downsampler above 4 kHz | at least 80 dB down (measured -85 dB) |
| Limiter, hostile input | never exceeds the ceiling |
| Real ASL3 node (Asterisk 22.10.1, app_rpt from asl3 3.10.9) | 30 of 30 checks |
| ... peak level in the node's recording | -5.31 dBFS |
| ... 3 s keyed | 2.92 s of audio at the node, no cue tone in it |
| ARM64 build | glibc 2.34 or newer (Move has 2.35) |

The local node stands in for the token service. Real App Authentication and the
older dialplan are covered by the live test below.

## Live test, 2026-11-29

From the Move's log; "reported" is the tester's account ("everything looks good").

| | 506316 (new dialplan) | 506318 (older dialplan) |
|---|---|---|
| Address | 45.56.100.84:4571 | 209.124.253.203:4569 |
| App login | OK, 284 ms | OK, 226 ms |
| Connect to ready | 2.0 s | 5.7 s |
| Audio received | 1074 frames, about 21 s | 512 frames, about 10 s |
| Audio sent | none | 747 frames, about 15 s |
| Late / concealed / skipped | 0 / 0 / 0 | 0 / 5 / 0 |
| Retransmissions | 0 | 0 |
| Disconnect | clean | clean |

- The older dialplan accepted an App Authentication login on 2026-11-29, before
  the ASL002 transition date of 2026-12-05.
- One audio frame overrun while loaded (frame time normal).
- No password in any Schwung log; no token in Movestar's log lines.

Second session (506318): connected in 5.4 s; 1794 frames sent (about 36 s),
933 received (about 19 s); 0 resent, 0 late, 5 concealed; no audio frame overruns
while loaded.

## Checklist

- [x] 506316 connects and its audio is received (log, reported).
- [x] 506318 connects; two-way audio (log, reported).
- [x] Delete or Disconnect ends the call cleanly (log).
- [x] No cue tone heard remotely, speaker active (reported).
- [x] First part of a transmission not clipped (reported).
- [ ] Level and quality as heard remotely: no detail yet.
- [x] Background: audio from the node received (reported; log: parked
      22:06:08-22:06:45 while connected, then resumed).
- [ ] Latched, then Back: released. Not reported, and the log does not record
      transmit start and stop.
- [x] Shift+Back while connected: call ended cleanly 234 ms later (log, reported).
- [ ] Wrong password: clean refusal.
- [ ] A long session in the background with Move playing.
