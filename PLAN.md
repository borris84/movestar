# Movestar — Implementation Plan

An AllStarLink client for Ableton Move, built as a Schwung **tool** module that
keeps running in the background.

Status 2026-11-29: Phases 0, 1 and 2 are complete, except that Opus has not been
tried against a node; see `docs/PHASE2-RESULTS.md`. Phase 3 passed live testing
(`docs/PHASE3-RESULTS.md`). Phase 4 passed live testing
(`docs/PHASE4-RESULTS.md`). Phase 5 was reported good in live use
(`docs/PHASE5-RESULTS.md`). Phase 6 is complete; recordings load into a Move
set, and a few live checks stay open (`docs/PHASE6-RESULTS.md`). Phase 7 was
reported good in live use (`docs/PHASE7-RESULTS.md`). Phase 8 is built, with
the main live checks passed (`docs/PHASE8-RESULTS.md`). Phase 9 releases from
the user's own GitHub repository. Everything still marked
**[VERIFY]** needs a hardware or live-network test before code depends on it.

---

## 0. What the research changed

Some of these findings change parts of the request. They are listed first
because they affect the design.

1. **Codec support is set by each node.** The stock ASL3 `[allstar-public]`
   stanza in `iax.conf` (the context App Auth calls land in) allows only `ulaw`,
   `adpcm` and `gsm`. SLIN16, G.722 and Opus will negotiate only on nodes whose
   operators added them, and Opus also needs an Asterisk Opus codec module on
   the node. **μ-law is the codec that will actually get used almost
   everywhere.** Movestar still supports all four with enable/disable and
   priority, and the Stats view shows what was negotiated. **Decided:** IMA
   ADPCM and GSM are also supported (both are in the stock stanza), for six
   codecs in all: SLIN16, G.722, Opus, μ-law, ADPCM, GSM.
2. **App Auth clients join as callsign links, and those are keyed by voice.**
   App Auth calls run `Rpt(${NODENUM},X)` under a callsign name. app_rpt treats
   these links as `RADIO_KEY_NOT_ALLOWED`: the first voice frame keys the link,
   and it stays keyed only while 20 ms frames keep arriving. RADIO_KEY is
   ignored. So PTT means "send continuous frames, including digital silence,
   then RADIO_UNKEY plus one CNG frame". "Mic muted when not transmitting"
   falls out of this naturally, because no frames are sent at all.
3. **Full duplex: Movestar can do it, but app_rpt usually won't return audio.**
   In live tests (the asl-client-examples README, §11.1) the node sent
   RADIO_UNKEY toward a callsign link as soon as that link keyed. app_rpt
   doesn't send a link's audio back to it while the link is transmitting.
   Movestar will never block receive while transmitting (true full-duplex
   audio path), but most nodes won't send you anything during your own
   transmission. **Accepted.** Measured later on a local ASL3 node: another
   user's audio does reach us while we transmit; our own does not.
4. **Connected-node lists come over the link.** The node sends `L T2000,R2001,…`
   text frames: right after connect, every 30 s, and within ~250 ms of a link
   being added. That gives the Connected Nodes view and the
   connect/disconnect announcements with no polling. Callsigns come from the
   node database (below).
5. **DTMF works over the link** as `D <node> <callsign> <seq> <digit>` text
   frames. That allows a DTMF pad page for node commands (`*3xxxx` and so on),
   if the node's `link_functions` allow them.
6. **Node directory and status are public.**
   - `https://allmondb.allstarlink.org/` (it redirects) returns ~42,000 lines of
     `node|callsign|description|location`, about 1.5 MB. Cache it on the
     device and search it locally.
   - `https://stats.allstarlink.org/api/stats/<node>` returns live stats,
     including `keyed`, `linkedNodes` and `access_webtransceiver`. That last
     field shows whether the node accepts app connections. Use it on demand
     for the selected result and the connected node only. Don't poll it in
     bulk.
   - Address lookup: DNS SRV `_iax._udp.<node>.nodes.allstarlink.org` (checked:
     node 2000 resolves to port 4569), then the A record.
7. **Test targets** (from the user, 2026-11-29; not yet connected to):
   - **506316** accepts App Auth through the new (not yet official) dialplan
     patch. SLIN16 and G.722. Automated: plays Amateur Radio Newsline, so good
     for receive, not for a two-way test.
   - **506318** has the older dialplan. It should accept App Auth through the
     server-side rewrite (see 8). SLIN16 and G.722. [VERIFY]
   - Node 2002, the AllStarLink Parrot, does **not** accept App Auth.
8. **ASL002 timing:** the transition starts 2026-12-05. During the transition,
   nodes that haven't updated still accept the new `TOKEN/CALLSIGN` format
   through the server-side `authwebphone.pl` rewrite (RV3), so one code path
   works for both old and new nodes.
9. **Naming:** the request calls incoming audio "TX audio (what is heard from
   other nodes)". This plan uses **Outgoing** for mic → network and
   **Incoming** for network → speaker, to avoid the TX/RX ambiguity.

---

## 1. Protocol: ASL002 App Authentication + IAX2

### 1.1 Token flow (per connection)
1. On first run, generate a UUIDv4 `client-id` and save it in
   `state/client_id`. Never regenerate it.
2. Before every call, `POST https://api.allstarlink.org/v1/appauth/request`
   with `{"username": CALL, "password": PW, "client-id": UUID, "request-id": n}`.
   - Always HTTP 200 on syntactically valid requests: **parse `status`**.
   - On 429, back off. Limits are 1 token/s per client-id, a 5-min block after
     20 s of over-limit requests, and max 3 live tokens.
   - On `status:false`, show "Login failed: check callsign/password". Never
     retry automatically in a loop.
3. Treat the token as consumed the moment the IAX NEW is sent, whatever
   happens next. Never reuse it.

### 1.2 IAX2 call (matches stock `[allstar-public]`)
| Element | Value |
|---|---|
| Host:port | SRV lookup above (manual override in settings) |
| USERNAME (IE 6) | `allstar-public` |
| Auth | MD5 challenge, secret `allstar` (configurable) |
| CALLED_NUMBER (IE 1) | `s` (verified against a real node) |
| CALLING_NUMBER (IE 2) | **target node number** (dialplan `NODENUM=${CALLERID(num)}`) |
| CALLING_NAME (IE 4) | `TOKEN/CALLSIGN`, callsign uppercase |
| CALLTOKEN (IE 54) | supported (stanza has `requirecalltoken=no`, other nodes may not) |
| CAPABILITY / FORMAT | 32-bit IEs 8/9 **plus** 64-bit CAPABILITY2/FORMAT2 (Opus is above bit 31). Bit values: GSM `1<<1`, ulaw `1<<2`, ADPCM `1<<5`, G.722 `1<<12`, SLIN16 `1<<15` (verified on a node), Opus `1<<34` [VERIFY] |
| Codec priority | One codec offered per call, in the user's order. A node's default is to pick from its own list, so offering several would ignore the user. On "Unable to negotiate codec" the next is tried with a new token (1.1 s apart); refusals are remembered 24 h. CODEC_PREFS is not sent |

Call lifecycle:
NEW → (CALLTOKEN) → AUTHREQ/AUTHREP → ACCEPT → ANSWER → **link list (`L`) from
the node, and 600 ms** → running → `!!DISCONNECT!!` text → HANGUP.

ANSWER alone does not mean success: on a bad token the stock dialplan answers,
waits a second and hangs up (found testing against a real node). A hang-up before
the link is ready is reported as "Node refused the connection". Without an `L`
frame the link is treated as ready after 2.5 s. Setup takes about 10 s because
the node plays a greeting before answering.

The IAX2 engine is a C port of what `~/projects/iax-test/asl_stress.py`
already does: reliable-frame ACK/retransmit, PING/PONG, LAGRQ/LAGRP, mini
frames with timestamp unwrap, VNAK handling.

### 1.3 Keying
Tones are sequenced so they can **never** reach the network, even when the
built-in speaker is feeding the mic:

- **PTT down:** play the key-up tone locally → wait for it to finish plus a
  short guard (~30 ms, covers speaker ring-out and the mic-path delay) →
  only then send RADIO_KEY (harmless) and start the 20 ms voice frames.
  Mic audio captured during the tone and guard is **discarded**, not
  buffered and sent late. Pauses during the transmission get encoded
  digital silence.
- **PTT up:** stop sending mic audio → limiter tail flush → RADIO_UNKEY →
  one CNG frame → **then** play the unkey tone locally.
- **Release during the tone** (a quick tap): cancel the tone. Nothing is
  sent, and no unkey tone plays.
- The key-up tone is kept short (default ~80 ms), since its length is
  added to the key-up delay. A tone set to Off means no delay beyond the
  guard.
- **Who is talking** beyond the connected node comes from app_rpt's `K?` query,
  which floods every linked node: sent only on request, at most every 10 s. It
  reports nodes' radio receivers, not app users.
- **Remote talker state:** voice arriving means keyed. RADIO_UNKEY means
  unkeyed, with a 1 s silence timeout as fallback (the `KeyTracker` approach).
  Switch to control-driven tracking if a RADIO_KEY ever arrives.

### 1.4 Text frames handled
`L` (node list, strip `R000000` truncation marker), `!NEWKEY1!` (ignore —
callsign link), `T` (telemetry, show as a status line), `M` (messages, show
and optionally speak), `!!DISCONNECT!!`. We **send** only `D` (DTMF) and
`!!DISCONNECT!!`. Never act on received `D` frames.

---

## 2. Schwung module shape

Pattern from `~/projects/wwvsim-schwung` (build, Docker cross-compile, tests)
and upstream `src/modules/tools/seq-test` (tool + DSP + background).

```json
{
  "id": "movestar",
  "name": "Movestar",
  "component_type": "tool",
  "dsp": "dsp.so",
  "ui": "ui.js",
  "api_version": 2,
  "tool_config": { "interactive": true, "skip_file_browser": true, "overtake": true },
  "capabilities": {
    "audio_out": true,
    "suspend_keeps_js": true,
    "suspend_self_managed": true
  }
}
```

Proven on the Move (Schwung 1.9.2):
- A parked tool's DSP keeps running and its audio is heard. `tick()` keeps
  firing with `globalThis.overtakeParked = true`.
- `suspend_self_managed` gives Movestar plain Back; it parks with
  `host_suspend_overtake()`. Shift+Back always quits. Resume keeps the instance.
- `audio_in` is left out on purpose: declaring it adds a speaker-feedback prompt
  at launch, and the DSP receives the mic either way.

Rules the module must follow:
- **Never name a param `load`, `unload` or `__ready`.** Schwung consumes them;
  `load` destroys the DSP.
- **Every write starts with a per-launch code** that the on-device UI reads with
  `get_param("session")`. Parameter writes can reach a tool from elsewhere than
  its own screen, and these ones connect, transmit and record. The code must
  never appear in `state` or anything else a web page is given. Writes without
  it are ignored and counted.
- In the foreground `set_param` can be dropped. Use the blocking form for user
  actions, at most one plain write per tick, and verify restored settings.
- `announce()` is silent while parked; call `host_send_screenreader` directly.
- `tick()` can stall for more than 500 ms (set changes). Anything that depends on
  JS must fail safe.
- All threads are created in `create_instance`; `render_block`, `set_param` and
  `get_param` run on the audio callback.

**Known limit (Schwung bug):** there is one tool DSP slot, and opening any other
interactive tool destroys the parked DSP, even a tool with no DSP of its own (seen
with File Browser). Causes: `startInteractiveTool` tests `dspStat[0] !== -1`,
which is always true for a missing file, and `exitToolOvertake` always unloads the
slot and evicts parked tools. Both were still in upstream HEAD on 2026-11-29. A
fix has to go into Schwung; a draft is kept outside this repository, not submitted. Changing Move sets does not
disconnect.

### 2.1 Threads (all inside dsp.so)
| Thread | Job | Talks to others via |
|---|---|---|
| `render_block` (RT, SPI frame) | copy mic block in, mixed block out. **Nothing else.** | lock-free SPSC rings |
| audio worker (10 ms cadence) | resampling, RNNoise, EQ/comp/limiter, codec encode/decode, tones | rings |
| network | UDP socket, IAX2 state machine, retransmits, jitter buffer | rings + atomic state snapshot |
| HTTP | token requests, node DB download, stats lookups | job queue |
| recorder | WAV writing, file splitting | ring |

`get_param("state")` returns a snapshot that never blocks the RT thread.
This is also the source for the Tool-tab web UI.

### 2.2 TLS / HTTP from the DSP
dsp.so runs Schwung's own `curl` (`/data/UserData/schwung/bin/curl`) from a
background thread, with the CA bundle shipped in the module (`certs/cacert.pem`).
The request body, including the password, goes to curl on stdin. Never `-k`; `-q`
comes first so no `.curlrc` can weaken that. Proven on the Move: a real token in
about 220 ms, a wrong password rejected cleanly, and an empty CA bundle refused.
No TLS library is linked. (Schwung's own `host_http_download` skips certificate
checks, so it is not used for anything sensitive. The node database and stats
downloads go through the same verified path.)

**The password at rest** (`src/dsp/secret.c`): `secrets/password.txt` is sealed
(encrypted and authenticated, HMAC-SHA256) with a key stretched from the CPU
serial number and the storage card ID, so the file is no use away from this Move.
Movestar seals what it saves itself, and what Schwung Manager writes within about
a second of seeing it, or at its next launch. It is not proof against someone who
can run code on the device. A password that no longer opens asks to be entered
again.

---

## 3. Audio architecture

**Internal work rate: 48 kHz** for both paths. Reasons:
RNNoise runs only at 48 kHz (480-sample, 10 ms frames); Opus is native 48k;
48→16k (÷3) and 48→8k (÷6) are integer ratios with clean FIR decimators.
Only one fractional conversion exists, 44.1↔48k (147:160), at the Move edge.
Move itself is fixed at 44.1 kHz / 128-frame blocks.

### 3.1 Outgoing (mic → network)
```
Move audio_in 44.1k, LEFT channel only (internal mic or line-in), × level-compensation trim
 → 44.1→48k polyphase resampler  (passband to 20 kHz: this IS the Opus LPF)
 → [RNNoise]          optional
 → Input Gain
 → [3-band parametric EQ]  optional (low shelf / peak / high shelf, f, gain, Q)
 → [Compressor]       optional (thresh, ratio, attack, release, makeup)
 → codec-rate stage:
      μ-law/ADPCM/GSM : FIR LPF, stopband begins at 4.0 kHz (passband ~3.6k), ÷6 → 8k
      SLIN16/G.722    : FIR LPF, stopband begins at 8.0 kHz (passband ~7.2k), ÷3 → 16k
      Opus            : stay at 48k (already 20 kHz band-limited by the resampler)
 → BRICK-WALL LIMITER, -5 dBFS ceiling, lookahead ~2 ms, NOT DEFEATABLE
   (runs at the codec rate, last stage before encode, so no later filter can overshoot it;
   set lower for lossy codecs, whose decoded peaks exceed their input: G.722 and
   ADPCM -7, Opus and GSM -8. Rare GSM/Opus transients can still pass -5 at the far end)
 → encode → 20 ms frames → IAX2
          └─► sidetone tap (exactly what is sent) → up to 48k → speaker mix
```
**Mic channel:** only the left channel is used. Measured on the Move: the
internal mic delivers identical left and right channels at full level, so the
**default trim is 0 dB**. Line in is not yet measured. The trim remains an
advanced setting.

About the "hard cut-off": no filter is a perfect wall at 4.0 kHz. The design
targets ≥80 dB attenuation *from* 4.0/8.0 kHz up, with the passband ending a
few hundred Hz below. Host tests measure the response (§8).

### 3.2 Incoming (network → speaker)
```
IAX2 → jitter buffer (adaptive, 40–200 ms) → decode (PLC on loss; Opus has its own)
 → up to 48k (×6 / ×3 FIR interpolators; Opus native)
 → [RNNoise] optional → [AGC] optional → Gain → [3-band EQ] optional
 → [Compressor] optional → [Limiter] optional, OFF by default
 → × background duck (only while suspended)
 → + local cue tones + sidetone
 → 48→44.1k → render_block out (stereo, duplicated mono)
```

### 3.3 Sidetone (off by default)
- Hear yourself, processed, while keyed. Tapped after the limiter, so you hear
  exactly what the network gets, codec band-limiting included.
- **Gated on `host_speaker_active() == false`** (headphones or line-out
  connected). Proven on the Move, parked included. The gate **closes at once** and
  **reopens only after 750 ms** of steady "headphones in", because the jack report
  flickers while a plug moves. It also closes if the UI has not reported for
  500 ms. On auto-mute, announce "Sidetone muted: headphones disconnected".
- Turning it on shows a warning screen (and screen-reader text) about
  feedback, and needs a confirm. [VERIFY] line-out cables and headphones present
  at power-on.
- Related default-on safety option: **"Duck incoming while transmitting on
  built-in speaker."** On the internal mic + speaker, incoming audio would
  otherwise go straight back out over the air.

### 3.4 Cue tones (local only, never transmitted)
- Key-up and unkey: short distinct blips or clicks (selectable: click / blip /
  off, with a level). Sequenced around the transmission so they're never
  sent (§1.3).
- Remote end-of-transmission: courtesy-style beep when the remote unkeys,
  with its own sound and level.
- Synthesized in the DSP (no assets) and mixed after the incoming chain.

### 3.5 CPU budget — [VERIFY on device]
Two RNNoise instances at 48k, Opus encode (complexity setting exposed),
FIR stages. All of it runs in the audio worker thread, nothing in the SPI
callback. Measure with Schwung's CPU view before adding more.

Phase 0 timing: a normal-priority 10 ms worker woke more than 5 ms late about 3.5
times a minute under a 3 ms load (worst seen 42 ms). At `SCHED_FIFO` 10, with no
load, the worst was 0.29 ms. **Plan: `SCHED_FIFO` 10 on cores 0-2** for the audio
worker, with enough output buffering to ride out a late wake. [VERIFY] with real
DSP load, parked, set playing; also watch for the ~50 ms stalls in Move's audio
seen once around volume changes (cause open).

---

## 4. Controls

Move surface: 32 pads, 16 step buttons, 8 touch knobs, jog wheel + click,
Shift, Menu, Back, Capture, Undo, Loop, Copy, Delete, Mute, Record, Play,
Sample, ◀ ▶, + −, 4 track buttons, master volume.

### 4.1 Requested functions
| Function | Control |
|---|---|
| **PTT: Play button** | Own mode setting, **default Latching** (press to key, press again to unkey). |
| **PTT: pads** | Whole bottom pad row, a big target that's easy to find by touch. Own mode setting, **default Momentary** (hold to talk). |
| **Quick Connect menu** | Track button 1 → Recent / Favorites / Enter Node / Search |
| **One-touch disconnect** | **Delete** |
| **Connected nodes list** | Track button 2 (scrollable with the jog wheel) |
| **Stats** | Track button 3 |
| **Settings** | Menu |

### 4.2 Suggested extra assignments
| Control | Suggestion |
|---|---|
| **Step buttons 1–16** | **Favorite speed-dials.** Press to connect. Shift+step saves the current node to that slot. LEDs: lit = assigned, flashing = connected. |
| **Record** | Start/stop recording (settings in §6) |
| **Capture** | **Retroactive save:** writes the last N minutes (rolling buffer, default 5) to a file. For "I wish I'd been recording that." |
| **Loop** | **Replay the last incoming transmission** locally (missed what they said). |
| **Shift+Loop** | The same replay **on the air**, as a transmission of ours, heard locally as it goes. The DSP presses and releases the key itself after the announcement, so tones, time limit and releases are those of talking. The mic is never sent during it; mic processing is skipped, the transmit limiter is not. Talking, Loop again, Delete, the background or a lost link end it. |
| **Undo** | **Reconnect** to the last node (also handy after a dropped connection). |
| **Copy** | Add current node to favorites |
| **Mute** | Mute incoming audio locally (connection stays up) |
| **Sample** | **"Where am I"**: speaks and shows connection, current talker, node count, PTT state. Mainly for screen-reader users. |
| **Track button 4** | DTMF pad page (pads become 0–9 * # A–D, sent as `D` frames) |
| **+ / −** | Incoming volume in 1 dB steps |
| **◀ ▶** | Page / move the cursor in text entry |
| **Pads (main view)** | Talk-state lights: red while you transmit, green while a remote talks, dim when idle |

### 4.3 Knobs (touch = speak name + value)
Home page: 1 Incoming Vol · 2 Mic Gain · 3 Sidetone Lvl · 4 Background Duck ·
5 Cue Level · 6 RNNoise Mic on/off · 7 RNNoise Incoming on/off · 8 Comp Mic amount.
On the DSP settings pages, knobs 1–8 map to whatever page is showing (EQ band
f / gain / Q, compressor parameters, and so on).

### 4.4 Safety
- **TX timeout timer**, default 180 s (matches app_rpt's `totime`). Unkeys
  with a warning tone and an announcement. Matters with latching PTT.
- Latched PTT **auto-unkeys when the module is suspended**, because the PTT
  control isn't reachable from Move's own screens.
- An optional **auto-reconnect** after a dropped connection (off by default):
  five attempts over about four minutes, never after either end hangs up.

---

## 5. UI views

| View | Contents |
|---|---|
| **Home** | Connected node + callsign + description · current talker · TX/RX meters · codec · PTT mode · REC indicator |
| **Quick Connect** | Recent (last 20, with time) · Favorites · Enter Node · Search |
| **Search** | Query by node number prefix, callsign, or free text (description/location) across the cached DB. Results show `506317  W1AW  Description`. Clicking a result shows a details card with a live stats lookup ("accepts app connections: yes/no") → Connect / Add to favorites. |
| **Connected Nodes** | Parsed from `L` frames: mode (Transceive/Monitor/Connecting), node, callsign, description. Jog scrolls; click → details. |
| **Stats** | Negotiated codec · connected-to · node count · bytes up/down (payload and on-wire) · packets, loss %, late frames · jitter-buffer depth · RTT (LAGRQ) · session time · own TX time |
| **Settings** | Account · PTT (Play mode, pad mode, each Momentary/Latching/Off) · Mic chain · Incoming chain · Codecs (enable + reorder: jog selects, Shift+jog moves, "Reset priority") · Cues · Recording · Accessibility · Background · Network (manual host override, DB refresh) |

### 5.1 Text entry (callsign, password, search, favorite labels)
- **Node numbers:** pads become a phone-style keypad (big 3×4 block, lit).
- **Text:** pads map to A–Z on page 1. Shift toggles lowercase, and a
  dedicated pad cycles to the digits + symbols page (passwords need symbols).
  The jog wheel also scrolls the full character set, as an alternative to
  the pads.
- Delete = backspace, ◀ ▶ = cursor, Back = cancel. The click enters the
  character the wheel picked; "Done" is where the wheel rests, so after typing on
  pads a click finishes.
- Every character is spoken as it's typed, **password fields included**.
  Deleting a character speaks what was removed ("deleted W"), and so does
  moving the cursor ("cursor after A").
- Autocomplete is dropped for now; Search finds a call sign's nodes.
- Schwung logs spoken text when debug logging is on, so password entry warns
  first.

### 5.2 Favorites
Stored in `config.json` as a `favorites` textarea, one `node | label` line
each. Both writers use that one file:
- the **device** writes it when you add, rename, reorder or delete on the unit;
- **Schwung Manager** writes it from its settings page;
- the module re-reads `config.json` once a second (the documented pattern).

Step-button slot assignments go in a `speed_dials` field in the same file.
`web_ui.html` (built from `src/web/page.html`) is the Tool tab in Schwung
Manager's Remote UI while Movestar runs: a favorites editor (add, rename, move,
drag, remove with undo, directory search) and a live view of the connection.
It saves through the manager's settings route, never through the DSP, and reads
the live view from `get_param("state")`, refreshed when `rui_poll` changes. It
cannot connect or transmit. The favorites and link-list formats are shared with
the on-device UI (`src/ui/25-shared.js`).

---

## 6. Recording

- **Folder:** `/data/UserData/UserLibrary/Samples/Movestar/`, where Move's
  sample browser can import from. (The `Samples` folder exists on the Move.)
- **Format:** 16-bit mono WAV at the codec's sample rate (8, 16 or 48 kHz), or
  at 44.1 kHz if chosen. Move loads low-rate files.
There are two independent recording features:

- **Record button: live recording.** Press to start, press again to stop.
  It records from that moment until you stop it, using the mode below.
  Default mode: *Continuous*. The Record LED and the Home screen show REC,
  and both start and stop are announced.
- **Capture button: retroactive save.** A rolling buffer always holds the
  last N minutes (default 5). Pressing Capture saves it to its own file.
  It works whether or not a live recording is running, and doesn't touch it.

- **Transmission boundaries:** an app_rpt node stays keyed, silent, for some
  seconds after a station stops, so compressed time, per transmission and replay
  judge by sound as well as keying (`docs/PHASE6-RESULTS.md`).
- **Modes (live recording):**
  - *Continuous* (default): real time, silence kept.
  - *Compressed time*: only while someone is transmitting. Gaps between
    transmissions are cut to a configurable pause (0–2 s, default 0.5 s).
  - *Per transmission*: one file per over. Good for chopping into a session.
- **Sources:** Incoming only / Incoming + Outgoing (mixed). Outgoing is
  recorded post-limiter (what was sent).
- **Naming:** `20261129-143502Z_506317_W1AW.wav` (UTC), with an optional
  `.txt` log of when each side talked. The station talking cannot be named.
- **A file belongs to one connection** and ends with it. Record stays on; the
  next connection, also to the same node, starts another. Nothing is written
  while not connected.
- Writer thread, files split at 15 minutes (5 to 60), and a stop when under
  500 MB is free. Nothing in the RT thread.

---

## 7. Accessibility

- Every view announces itself on entry. Every list item, knob touch and
  knob turn is announced through `host_announce_screenreader` / the shared
  `screen_reader.mjs`. Signs are spelled out ("minus 3 dB"), as learned in
  wwvsim.
- **Node numbers:** `speakNode("506317") → "5 0 6 3 1 7"`. The screen shows
  `506317`. One helper used everywhere, with a unit test.
- **Callsigns** are always paired with node numbers: "Node 5 0 6 3 1 7,
  W1AW". A call sign goes to the speech engine as one capitalised word, which it
  pronounces best (tested on the Move; spelling the letters apart sounded odd).
  NATO phonetics could be an optional setting later.
- **Status announcements** (setting, **off** by default): node connected or
  disconnected (from `L` diffs) and incoming text messages. Rate-limited and
  merged ("3 nodes connected") so a hub's churn doesn't flood the speech queue.
  Own connect/disconnect/failure, TX timeout and sidetone auto-mute are always
  spoken (`docs/PHASE7-RESULTS.md`).
- Help (`help.json`) covers every control.

---

## 8. Background operation

- Stays connected and keeps playing audio when parked (proven, §2), except for
  the single-slot limit described there.
- **Background volume drop** (setting, default 0 dB = off): `ui.js` reports
  `globalThis.overtakeParked` to the DSP. Proven on the Move.
- Warn the user (help text, and an announcement on first park) that opening
  another tool disconnects, until Schwung is fixed.
- PTT while backgrounded isn't possible (Move owns the controls), so latched
  PTT is released on suspend.

---

## 9. Repository layout (mirrors wwvsim-schwung)

```
Movestar/
  src/module.json  src/settings-schema.json  src/help.json  src/ui.js
  src/ui/            views, text entry, speech helpers (.mjs)
  src/dsp/
    plugin.c         API v2 glue, params, state snapshot
    iax2.c/.h        protocol engine
    rpt_text.c/.h    L / T / M / D frames
    appauth.c/.h     ASL002 token client
    childproc.c/.h   run curl: stdin, stdout, timeout, cancel
    http.c/.h        HTTP worker over the bundled curl
    resolve.c/.h     SRV + A node lookup
    nodedb.c/.h      allmondb cache + search index
    jitterbuf.c/.h
    codecs/          ulaw, g722 (Asterisk/spandsp public-domain), opus glue, slin16, (adpcm, gsm)
    dsp/             resample, fir decimators, eq, comp, limiter, agc, rnnoise glue, tones
    recorder.c/.h
    rings.h          SPSC rings
    plugin_api_v1.h  vendored verbatim
  third_party/       opus, rnnoise (pinned, licenses in THIRD_PARTY_LICENSES.md)
  scripts/           Dockerfile, build.sh, build-deps.sh, install.sh, test.sh
  tests/host/        macOS-native unit tests
  tests/net/         Python harness: fake IAX2 server + py-iax2 interop
  .github/workflows/release.yml   release.json
```

Licenses: Opus and RNNoise BSD-3; G.722 public domain (Steve Underwood's
code as in Asterisk). curl is Schwung's, not shipped. No GPL code
copied in. The asl-client-examples are a protocol reference only.

---

## 10. Testing

- **Host unit tests (macOS):** `speakNode`; FIR responses (assert ≥80 dB from
  4.0/8.0 kHz up, passband ripple); the limiter never exceeds -5 dBFS on
  pathological input (full-scale square waves, inter-sample peaks); codec
  round-trips; IAX2 frame build/parse; `L`-list parsing and diffs; token
  JSON parsing (200 + `status:false`, 429, malformed).
- **Scripted far end** (`tests/host/test_iax2.c`): state machine, retransmit,
  loss, duplicates and random input.
- **Real node** (`tests/net/run.py`): official ASL3 packages in Docker, with the
  shipped `[allstar-public]` dialplan except for the token check. Covers login,
  keying as the node sees it, the limiter ceiling and absence of cue tones in the
  node's recording, receive audio, keepalive, disconnect, bad token, call token
  and a vanished node.
  Seven independent groups, run side by side or by name (`run.py reconnect`;
  `run.py --list`).
- **Live:** 506316 (new dialplan) and 506318 (older dialplan), so both token
  validation paths are exercised; both for μ-law, SLIN16 and G.722. Opus needs a
  node with an Opus module. The Docker node covers all codecs but Opus.
- app_rpt on the test node mixes at 8 kHz whatever codec is negotiated, so
  wideband codecs end at the node. 506316, which does not run Asterisk, passes
  the full band (confirmed live). The user plans to move their servers to their
  fork of ampersand once it has more features.
- **Tone isolation:** on the built-in speaker, record what the node receives
  for many PTT presses (Parrot echo or the node's own recording). Assert no
  trace of the key-up or unkey tone.
- **Device:** CPU view, 1-hour soak in the background, headphone
  plug/unplug during sidetone, and a full screen-reader walkthrough.

---

## 11. Phases

| Phase | Deliverable | Exit check |
|---|---|---|
| **0 Spikes (done)** | Tool skeleton with audio_in→audio_out passthrough. Background behavior + suspend detection (§8). Feedback-protection gate doesn't mute us. TLS POST from dsp.so. SRV lookup on device. Measure L/R mic levels (internal mic and line-in) to set the compensation trim. | Mic audible through the module while suspended; token fetched on device |
| **1 Link (done)** | IAX2 engine + App Auth + μ-law, fixed node, hold-Play PTT, minimal Home screen | Receive from 506316; two-way audio confirmed through 506318 or another node someone can listen on |
| **2 Audio core (done; Opus untested on a node)** | 48k engine, resamplers, decimators, non-defeatable limiter, jitter buffer, cue tones, all codecs + priority | Filter/limiter tests pass; negotiate each codec on a test node |
| **3 Navigation (done)** | Quick Connect, favorites (on-device + config.json), node DB + search, recents, step speed-dials, text entry, account entry | Connect to any node without a computer |
| **4 Views (done)** | Connected Nodes (`L`), Stats, talker display, DTMF page, Undo/Mute/Sample | — |
| **5 Processing (done)** | Gain/EQ/comp on both paths, RNNoise both, AGC incoming, sidetone + gating, duck-on-speaker | CPU within budget |
| **6 Recording (done)** | 3 modes, sources, Capture buffer, Loop replay | Files import into a Move set |
| **7 Background & polish** | Background duck, auto-reconnect, TX timeout, announcements, help.json | Screen-reader walkthrough clean |
| **8 Web** | settings-schema complete; web_ui.html Tool tab (favorites editor + live dashboard) | — |
| **9 Release** | GitHub Actions build, release.json, README, in the user's own GitHub repository; no Schwung catalog entry | — |

---

## 12. Decisions and open questions

Decided (2026-11-29):
- ADPCM and GSM added (six codecs total).
- The full-duplex caveat is accepted.
- You have a test node that can enable the non-standard codecs.
- Opus testing waits for support in your ampersand fork. ADPCM and GSM testing
  is low priority. Most app-login nodes permit only mu-law, some also GSM.
- PTT: Play and pads have separate mode settings. Defaults: Play latching,
  pads momentary.
- PTT tones play **before** transmitting starts and **after** it ends, so
  they can never be transmitted (§1.3).
- Mic: left channel only, with a level-compensation trim measured on the
  device (§3.1).

- Passwords are spoken as typed, and deletions are announced too.
- The Record button toggles live recording (default mode Continuous),
  separate from Capture's retroactive buffer.

- Schwung single-slot bug: draft an upstream fix for review (not submitted
  without approval).

- Two-way test: the user can hear what Movestar transmits through 506318.
- The Schwung fix is parked as low priority (draft kept, not submitted). Until
  then the single-slot limit (§2) stands.

Decided (2026-11-30):
- Movestar is published to the user's own GitHub repository only. It is not
  submitted to the Schwung catalog: it is too niche.

- SLIN16, G.722 and Opus start off; the priority order is unchanged, so mu-law
  is asked for first. Saved codec choices are left alone.

No open questions remain for Phase 1.

Carried over from Phase 0, untested: line in (levels and detection), line-out
cable, headphones present at power-on, background duck at 0 dB, parking with
Shift+Vol+Back, and whether an overtake module, a chain-slot load, another tool
with a DSP or Move's sequencer drop a parked connection.
