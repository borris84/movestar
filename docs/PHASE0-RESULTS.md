# Phase 0 results

Status as of 2026-11-29: **Phase 0 closed. Exit check met (mic audible while
parked; real token fetched).** Items still marked untested are carried forward,
not passed.

## Verified off the device

| Check | Result |
|---|---|
| Host tests, macOS, with ASan/UBSan | pass |
| Host tests, Linux (Docker), with ASan/UBSan | pass |
| ARM64 cross-build | pass; needs glibc 2.34 or newer; links only libc and libm |
| Live SRV + A lookup of node 2002 (macOS and Linux, not the Move) | `2002.nodes.allstarlink.org`, 13.216.50.205:4569 |
| Bundled certificate file reaches `api.allstarlink.org` (macOS curl, not the Move's) | pass; an empty trust store fails with curl exit 77 |
| Login request | tested only against a stand-in for curl. **No real login has been attempted.** |

## Read from Schwung source, to confirm on the device

- Parked tools keep ticking with `globalThis.overtakeParked` set.
- One tool DSP slot: another tool or the WAV preview can destroy a parked DSP.
- `announce()` is silent while parked (it checks that the Schwung screen is
  showing), so background speech calls `host_send_screenreader` directly.
- `set_param` from a foreground tool can be dropped if the channel is busy.

## Running the spikes

1. `./scripts/probe.sh` (read-only). Prefix `MOVE_HOST=ableton@<ip>` if
   `move.local` does not resolve.
2. Quit Movestar if it is loaded (Shift+Back), then `./scripts/install.sh`.
3. Debug logging is already on for this Move.
4. Watch: `ssh ableton@move.local 'tail -f /data/UserData/schwung/debug.log' | grep movestar`
5. In Schwung Manager, set Movestar's call sign and password.
6. Open Movestar from the Tools menu. Jog chooses, click changes or runs,
   Back parks it, Shift+Back quits.

The log records parking, jack changes, monitor muting, level captures, lookup
and login outcomes, load/unload, and a timing line every 30 s. It never contains
the password or token.

## Spikes

Evidence: **log** = `debug.log` on the Move; **reported** = tester's account.

### 1. Park and resume: pass
- [x] Test tone continues on Move's own screens (reported).
- [x] Resume keeps the same DSP instance and settings (log, three resumes).
- [x] Shift+Back destroys the instance; threads stopped in 24-46 ms (log).
- [x] No speaker feedback prompt on launch (reported).

### 2. Background duck and speech: mostly pass
- [x] Tone drops when parked at -12 dB, returns on resume (reported).
- [x] Park message heard (reported).
- [ ] Duck at 0 dB gives no change: untested.
- [ ] Through Shift+Vol+Back: untested.

### 3. What destroys a parked DSP: partly tested

| Action while parked | Parked DSP survives? | Evidence |
|---|---|---|
| Open another tool without a DSP (File Browser) | **No, destroyed on open** (twice) | log |
| Change Move set (twice) | Yes | log; monitor muted about 0.7 s each time |
| Open another tool that has a DSP | expected no (single slot) | untested |
| Open an overtake module | expected no (quitting it unloads the slot) | not seen in log |
| Load a module into a chain slot | | not seen in log |
| Preview a WAV in the file browser | not reachable: opening the browser already destroys it | |
| Leave parked, use Move's sequencer | | not recorded |

Cause, in Schwung 1.9.2 `shadow_ui.js` (also in upstream HEAD on 2026-11-29):

1. `startInteractiveTool` tests `dspStat[0] !== -1`. QuickJS `os.stat` returns
   `[null, errno]` for a missing file, so every interactive tool looks as if it
   has a `dsp.so`. Loading the missing file first retires the DSP in the slot.
2. `exitToolOvertake` always unloads the DSP slot and evicts parked tools, even
   if the tool being quit never loaded a DSP.

Fixing only (1) would still lose the parked tool on (2).

**JS stalls:** during a set change the tool's `tick()` stopped for more than
500 ms, so the monitor's watchdog muted it and then reopened. That is the
fail-safe working. Anything that depends on the JS side (jack gating, PTT
release) must tolerate such stalls.

### 4. Mic monitor and jack detection: partly tested
- [x] Headphones: mic heard (reported; log shows the gate opening).
- [x] **Parked: mic still heard** (exit check; log shows the gate open through two parks, no flapping).
- [x] Unplug and replug in the foreground: speaker detected and monitor closed, same log timestamp.
- [x] Unplug **while parked**: speaker detected and monitor closed (log, 19:58:20;
      replug reopened it at 19:58:26).
- [x] Settle delay: monitor opened 753 ms after launch and 750 ms after a replug;
      closed at once on unplug (log, 20:29).
- [ ] Line out cable to a speaker: untested.
- [ ] Headphones in before power-on, then removed: untested.
- [ ] Line in cable: untested.

### 5. Mic levels: internal mic done, line in untested
Mic trim 0 dB, dBFS.

| Source | L peak | L rms | R peak | R rms | L-R rms |
|---|---|---|---|---|---|
| Internal mic, capture 1 | -5.8 | -21.2 | -5.8 | -21.2 | silent |
| Internal mic, capture 2 | -11.7 | -25.8 | -11.7 | -25.8 | silent |
| Internal mic, capture 3 | -4.2 | -19.2 | -4.2 | -19.2 | silent |
| Line in, mono source (TS plug) | | | | | |
| Line in, stereo source | | | | | |

Internal mic: both channels are identical, so the left channel alone is at full
level. **Default trim: 0 dB** (line in still to be measured).

### 6. Node lookup on device: pass
- [x] 2002 -> 13.216.50.205 port 4569, 164 ms (log).

### 7. Login: success path pass
- [x] Correct password: "Login OK, HTTP 200", 231 ms (log). First real App Auth token fetched.
- [x] Wrong password: "Login rejected, HTTP 200" (log, 20:21:41), then OK again at 20:21:57.
- [x] `state/client_id` created, mode 600; unchanged after a second login (file time still the first login).
- [x] Empty certificate bundle fails on the Move's curl (probe).
- [x] Password appears in no log file under `/data/UserData/schwung`; no 64-hex
      string in Movestar's log lines.

### 8. Timing: measured; realtime not measured under load
Parked, normal (`SCHED_OTHER`) worker at a 10 ms period. Counts are differences
between the 30 s log lines. *Timing us* was not reset between runs, so worst-case
figures belong to the whole session.

| Worker | Load | Window measured | Late over 2 ms | Late over 5 ms | Audible (reported) |
|---|---|---|---|---|---|
| Normal | 0 ms | 13.5 min | 18 (1.3/min) | 0 | a couple of dropouts when changing volume |
| Normal | 3 ms | 8 min | 117 (15/min) | 28 (3.5/min) | none |
| Realtime | 0 ms | 10 min, in the foreground, set not running | 0 | 0 (worst 0.29 ms) | no dropouts |
| Realtime | 3 ms | not run | | | |

- Movestar's `render_block` maximum: 42 us (31 us in the first minute).
- Worst worker lateness seen: 42.5 ms, once, between 19:58:05 and 19:58:35 (a
  period that included parking and unplugging).

**Volume-change dropouts.** Move's audio callback stalled about 49 ms between
20:07:03 and 20:07:06, about 50 ms between 20:10:05 and 20:10:35, and 8.6 ms
around 20:15:33. Each period includes volume knob use. The first two fell in the
0 ms run, matching the report. Movestar's own callback time was far too short to
account for them, and the log also shows long stalls at times when Movestar was
not loaded. **Cause not established**; needs the same volume changes with Movestar
quit. The worker load setting does not touch the volume path, so the difference
between the two runs is not evidence about load.

`SCHED_FIFO` priority 10 is permitted (log: "applied").

**Volume control test.** With Movestar quit (20:22-20:29, set playing for under
two minutes of it) and again during the realtime run (set not running), volume
knob use produced no long stalls and none were heard. The earlier 49-50 ms stalls
happened with a set playing and Movestar parked, a combination not repeated, so
**their cause is still open**. Watch for them in Phases 1 and 2.

Scheduling choice for the Phase 2 audio worker: **`SCHED_FIFO` priority 10**
(below Move's audio threads at 70), provisional until measured with real DSP load
while parked and a set is playing.

## Found in testing and fixed

| Problem | Cause | Fix |
|---|---|---|
| "Muted because the speaker is in use" spoken with headphones in | Announced from the DSP's gate before it had reported back | Worded from the jack state |
| Settings lost after Shift+Back | Never saved to disk | Saved to `state/ui-settings.json`, restored on load (log: monitor back on after a fresh load) |
| Changing *Worker load* stopped all audio; once saved as 3 ms, every launch died within 0.2 s and settings appeared lost | The param was named `load`. Schwung reads `overtake_dsp:load` as "load the DSP at this path", so it destroyed Movestar and tried to open a file called `1` | Renamed to `work`; the UI test now rejects `load`, `unload` and `__ready` (retested: load toggled, quit at 3 ms and reopened, engine stayed up) |

| The monitor reopened for about 0.1 s while headphones were being pulled out | The jack report flickers while the plug moves (log, 19:58:20: out, in, out within 0.2 s) | Closes at once; reopens only after 750 ms of steady "headphones in" (retested on the Move) |

**Rule for all later phases:** never use `load`, `unload` or `__ready` as a
Movestar param name.

## Device facts (probed 2026-11-29)

| Item | Value |
|---|---|
| Kernel / CPU | 5.15.92-rt57-v8, aarch64, 4 cores |
| glibc | 2.35 (module needs 2.34) |
| Schwung | 1.9.2; has `overtakeParked`, `suspend_self_managed`, `host_suspend_overtake`, `host_speaker_active`, `host_line_in_connected`, `host_send_screenreader` |
| Shared UI helpers | all four present, with the functions and options `ui.js` uses |
| curl | `/data/UserData/schwung/bin/curl` 8.18.0, OpenSSL 3.6.0; runs with a minimal environment |
| Certificate check on the Move | bundled `cacert.pem`: HTTP 302, verify 0. Empty bundle: fails, exit 77 |
| Processes | MoveOriginal, shadow_ui and schwung-manager run as `ableton` |
| DNS | local resolver on `::1` and `127.0.0.1` |
| Samples folder | `/data/UserData/UserLibrary/Samples` exists (also `UserLibrary/Recordings`) |
| Free space | 420 GB on `/data` |
| Debug log | already enabled |

The installed `dsp.so` matches the local build (SHA-256 `052f7804…`).
