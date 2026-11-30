# Phase 6 results

Status 2026-11-30: **version 0.6.0 built, tested off the device and installed on
the Move. Live checks pending.**

## What is in the build

| Control | Does |
|---|---|
| **Record** | Starts and stops a live recording. Works on every screen, carries on in the background |
| **Capture** | Saves the last few minutes (default 5) to their own file, recording or not |
| **Loop** | Replays the last transmission received, up to 2 minutes of it |
| **Recording** menu | The same three actions, and the settings below |

| Setting | Choices | Default |
|---|---|---|
| Mode | Continuous, Compressed time, One file per transmission | Continuous |
| Longest pause (compressed) | 0 to 2 s; never shorter than 0.25 s | 0.5 s |
| Record my transmissions | On, Off | On |
| Recent audio kept | Off, 1, 2, 5, 10, 15 minutes | 5 |
| Longest file | 5, 15, 30, 60 minutes | 15 |
| Sample rate | Match codec, 44.1 kHz | Match codec |
| Time log text file | On, Off | Off |

- Files: `/data/UserData/UserLibrary/Samples/Movestar/` (in Move: Samples,
  Movestar), 16-bit mono WAV, named `20261130-143502Z_506317_W1AW.wav`. Date and time are **UTC** (the Move's
  clock is UTC), hence the Z. Saved recent audio ends in `_recent`.
- Incoming audio is recorded after incoming processing and before volume, mute
  and background cut. Outgoing audio is recorded exactly as sent.
- A recording stops by itself when less than 500 MB is free. The file header is
  brought up to date every 5 s, so a file stays readable if power is lost.
- Replay plays at the listening volume, even when muted, in place of the live
  audio, after a one second pause for the announcement. Keying or leaving for the
  background stops it. Sounds shorter than a second (courtesy tones, kerchunks)
  do not replace the transmission to replay.
- Nothing recorded for replay or Capture outlives quitting.

## Sample rate
With **Match codec** a file has the codec's rate: 8 kHz (mu-law, ADPCM, GSM),
16 kHz (G.722, SLIN16) or 48 kHz (Opus). Audio is converted from 44.1 kHz as it
is written, and kept in step to within a sample.

- Only a connection is recorded, from the node's answer to the hang-up. The file
  ends there. Record stays on, and the next connection, also to the same node,
  starts another file. So a file's name, rate and contents belong to one
  connection. (Asked for after the first live test, where a file named for one
  node went on to take audio from the next.)
- Saved recent audio takes the latest connection's rate; audio from an earlier
  codec is converted to it.
- Replay and the buffers stay at 44.1 kHz.

## Finding: keying alone does not mark a transmission
An app_rpt node stays keyed, sending silence, for some seconds after a station
stops. Judged by keying alone, a test with one received and one sent
transmission gave a single file, and compressed time kept the dead air. A
transmission therefore ends when nobody has been keyed for 0.3 s, or when a
keyed node has been silent (below -50 dBFS) for 1.5 s. Replay uses 2 s.

Consequences to judge on air:
- Replies closer together than 1.5 s share one file.
- A pause longer than 1.5 s inside one transmission splits it.
- A courtesy tone sent well after an over may get a short file of its own.
- A station quieter than -50 dBFS counts as silence (continuous mode keeps it).

## Verified off the device

| Check | Result |
|---|---|
| Host tests, macOS and Linux, ASan/UBSan | pass (the UI test runs on macOS only) |
| Local ASL3 nodes (`tests/net/run.py`) | 166 checks, 0 failures |
| ARM64 build | glibc 2.34 or newer (Move has 2.35) |
| Install | Movestar was not loaded; files on the Move match the build |

Through the test node (mu-law): continuous length matched the time it ran;
transmitted audio peaked at about -5.3 dBFS in the file with no gaps; per
transmission gave one file for the node and one for us; compressed time cut 34.0 s
to 15.4 s; saved recent audio was exactly 60 s with a 1 minute buffer; replay
started 1.2 s after the request; quitting during a recording left a good file.
Files matching the codec came out at 8 kHz on mu-law and 16 kHz on SLIN16, the
latter keeping a 6 kHz tone; 44.1 kHz was produced when chosen. A recording
left on across two connections gave each its own file, finished at the
disconnect.

## Memory and storage
About 60 MB of memory at the default settings (50 MB more with a 15 minute
buffer); the Move had 1.1 GB available. An hour of recording is 58 MB at 8 kHz,
115 MB at 16 kHz, 318 MB at 44.1 kHz and 346 MB at 48 kHz; the Move had 420 GB
free. Whether Move holds a low-rate file at that rate in memory, or converts it
on loading, is not known.

## Differences from the plan
- Files split at 15 minutes by default, adjustable to 60: Move holds a set's
  samples in memory at twice their file size or more, which for an hour at
  44.1 kHz would be about 640 MB.
- The plan had every file at 44.1 kHz; matching the codec was added on request.
- The time log lists when each side talked and the node. It cannot name the
  station talking: the link does not say, and asking floods the linked nodes.
- Recent audio is only kept while connected.

## Live results (2026-11-30)
On the Move, before the change to one file for each connection: the recording
modes behaved as expected, and 8 kHz and 16 kHz files loaded into a set and
played properly. The 15 files checked on the device were 16-bit mono with true
headers.

## Live checklist
- [ ] A disconnect finishes the file, REC stays on, and the next connection
      starts another.
- [ ] Version 0.6.0.
- [ ] Record: spoken at start and stop, red button, REC on screen.
- [ ] A recording carries on in the background and stops cleanly afterwards.
- [x] **Files load into a Move set from Samples, Movestar**, at the right pitch
      and speed at 8 and 16 kHz.
- [ ] Both sides sound right and at sensible levels.
- [ ] Compressed time and per transmission on a busy node.
- [ ] Capture saves what was just heard.
- [ ] Loop replays the transmission you expect; a second press and keying stop it.
- [ ] No dropouts while recording with a set playing.
- [ ] Quitting during a recording leaves a good file.
- [ ] Settings kept after quitting; talking and receiving as before.
