# Phase 2 results

Status 2026-11-29: **version 0.2.0 passed live testing ("everything looks
good"). SLIN16, G.722 and mu-law negotiated and carried audio live; ADPCM and
GSM on the local test node only. Opus has not been tried against any node.**

## What is in the build
- Six codecs: SLIN16, G.722, Opus, mu-law, ADPCM, GSM, with on/off and priority
  (Codecs screen). Movestar offers one codec per call, from the top of the list;
  if the node refuses it, the next is tried with a new token, and the refusal is
  remembered for 24 hours.
- 48 kHz processing, with a low-pass per codec rate (4, 8 or 20+ kHz).
- The fixed transmit limiter at the codec rate, with a margin for lossy codecs.
- Adaptive receive buffer (40 to 200 ms) with loss concealment.
- Key sound (blip, click, off) and end-of-over sound (beep, chirp, off), with
  levels (Sounds screen).
- Transmit start and end are written to the log.

## Verified off the device

| Check | Result |
|---|---|
| Host tests, macOS and Linux, ASan/UBSan | pass (the UI test runs on macOS only) |
| Real ASL3 node (`tests/net/run.py`) | 73 checks, 0 failures |
| ARM64 build | glibc 2.34 or newer (Move has 2.35); only the plugin entry point exported |
| Install | files on the Move match the build; config, password and state kept |

### Per codec, on the test node
A 700 Hz tone driven well into the limiter, measured in the node's recording.

| Codec | Negotiated | Peak at node | Above 4 kHz | Receive |
|---|---|---|---|---|
| SLIN16 | yes | -5.00 dBFS | 5 and 6 kHz leave Movestar intact | clean |
| G.722 | yes | -6.95 dBFS | see below | clean |
| mu-law | yes | -5.31 dBFS | removed, no alias | clean |
| ADPCM | yes | -6.43 dBFS | removed, no alias | clean |
| GSM | yes | -5.14 dBFS | removed, no alias | clean |
| Opus | **not tested** | | | |

Priority beats the node's own order; a refused codec falls back to the next
(about 1.1 s per refusal); refusals are remembered; a node that accepts none is
reported as such.

## Findings

1. **The test node mixes at 8 kHz.** The node's channel for our call reads and
   writes 8 kHz audio whichever codec is negotiated, and current app_rpt source
   asks for 8 kHz. So SLIN16 and G.722 carry wideband audio to the node, which
   then reduces it to telephone bandwidth. On such nodes they add no bandwidth
   to what others hear, and SLIN16 uses about four times the data of mu-law.
   Measured with two Movestar clients linked through that node, same codec on
   both, levels at the listener relative to 1 kHz:

   | Sent | SLIN16 | G.722 | mu-law |
   |---|---|---|---|
   | 3000 Hz | 0.0 dB | -0.1 dB | +0.2 dB |
   | 3800 Hz | -26.7 dB | -3.5 dB | -12.0 dB |
   | 4500 Hz | -93.5 dB | -17.8 dB | -97.7 dB |
   | 5000 Hz | -94.5 dB | -41.2 dB | -93.7 dB |
   | 6000 Hz | -101.3 dB | -99.9 dB | -112.5 dB |

   G.722's residue near 4.5 kHz goes with a stronger fold below 4 kHz
   (-9.5 dB at 3500 Hz for a 4500 Hz tone): it is an artifact, not passed audio.
   **Decided:** keep G.722 and SLIN16; a wideband route that does not use
   Asterisk is planned for later.
2. With G.722, this node's conversion to 8 kHz folds some of our upper band
   back: a 5 kHz tone appeared at 3 kHz, 22 dB down. 6 kHz was gone.
3. **ADPCM bug, fixed.** Our ADPCM differed from Asterisk's in rounding and
   clamping, which distorted audio in both directions. Now matched and tested.
4. **Stock ASL3 does not load the G.722 or resampling modules.** A node that
   allows `g722` or `slin16` without loading them accepts the call and then
   hangs up. Movestar reports "Node refused the connection" and does not fall
   back, because a rejected token looks the same. Turn the codec off for that
   node.
5. **Lossy codecs rebuild peaks higher than their input.** What enters every
   encoder is strictly limited; to keep the far end under -5 dBFS the limiter
   sits lower for these codecs:

   | Codec | Limiter | Far-end peak, speech (+6 dB into limiter) | Same, +18 dB |
   |---|---|---|---|
   | G.722 | -7 dBFS | 0.65 dB under | 0.65 dB under |
   | ADPCM | -7 dBFS | 1.12 dB under | 0.63 dB under |
   | Opus | -8 dBFS | 0.84 dB under | **0.54 dB over** (0.002% of samples) |
   | GSM | -8 dBFS | 1.03 dB under | **4.44 dB over** (0.003% of samples) |

   "Under" and "over" are relative to -5 dBFS, worst single sample, decoded
   locally. Speech was 118 s from four macOS synthetic voices, not a microphone.
   Synthetic stress signals push Opus and GSM over far more often. A strict
   far-end ceiling would need Movestar to decode each frame itself and re-encode
   the ones that overshoot.

## Opus
Encoding and decoding pass locally. The official ASL3 packages used for the test
node include no Opus module. Building a third-party one into the test container
was blocked by Claude Code's permission check and has not been done.

## Live test, 2026-11-29

From the Move's log; "reported" is the tester's account.

| Node | Codec | Audio received | Audio sent |
|---|---|---|---|
| 506318 | SLIN16 | 135 frames | 432 frames |
| 506318 | G.722 | 135 frames | none |
| 506318 | mu-law | 827 frames | 1355 frames |
| 506316 | G.722 | 1905 frames | none |
| 506316 | SLIN16 | 1174 frames | none |
| 55553 | G.722 | 894 frames | 394 frames |
| 55553 | mu-law | 617 frames | 295 frames |

- 55553 refused SLIN16; Movestar fell back to G.722 with a new login, about
  1.3 s later.
- **506316 passes the full band with SLIN16 and G.722** (reported). It does not
  run Asterisk, so it is not limited by app_rpt's 8 kHz. This is the first
  end-to-end confirmation of wideband receive.
- A transmission in progress ended 6 ms after Movestar went to the background.
- 0 late packets, 0 retransmissions, at most 7 concealed frames per call.
- One audio frame overrun while loaded (the Move logged them at a similar rate
  with Movestar not loaded).

## Deferred (decided 2026-11-29)
- Opus testing waits for the user's ampersand fork, which needs significant work
  to support it.
- Thorough ADPCM and GSM tests are low priority and come later. Most nodes that
  take app logins permit only mu-law, and some GSM.

## Checklist

- [x] 506316 and 506318 connect (log).
- [x] SLIN16, G.722, mu-law: connect and receive (log); full band on 506316 with
      SLIN16 and G.722 (reported).
- [ ] ADPCM and GSM on a live node.
- [ ] Opus, on a node that has it.
- [x] Latched or held, then Back: released (log; closes the Phase 1 item).
- [x] Overall behaviour (reported: "everything looks good"). No separate detail
      on remote level per codec or on each sound style.
