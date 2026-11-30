# Phase 7: background and polish

Version 0.7.0.

## What is new

| Setting (Options) | Choices | Default |
|---|---|---|
| Time limit | 30, 60, 90, 120, 180 s | 180 s |
| Reconnect | Off, On | Off |
| Announce | Off, On | Off |

- The first time Movestar goes to the background it also says that opening
  another tool disconnects. Later times it only says it is in the background.
- "EQ settings" and "Comp settings" are spoken as "Equalizer settings" and
  "Compressor settings".

## Time limit
A transmission that reaches the limit is ended by the DSP, with the three low
beeps and "Transmit time out". 180 s is app_rpt's default limit, and the
longest offered.

## Reconnect
- Only after a connection that was up is **lost**. Not after Delete, after the
  node hangs up, or when a call never came up.
- Attempts follow 3, 10, 30, 60 and 120 s waits (about four minutes), each with
  a fresh login. It carries on in the background.
- Spoken: "Connection lost. Reconnecting in 3 seconds", then either the usual
  "Connected to ..." or "Could not reconnect to ...". The attempts in between
  are quiet.
- A refused login, a node that turns us away, or another failure that will not
  pass by itself ends the attempts at once.
- Delete cancels. So do connecting to a node, Undo (which tries at once) and
  switching the setting off.
- Latched transmit is released when the connection drops, and stays released.

## Announcements
- Nodes joining and leaving: up to two are named, more are counted ("4 nodes
  connected"). Gathered for 3 s, at most once in 10 s, held while transmitting
  and while something else is being said. Someone who drops and returns before
  it is said is left out.
- Not announced: the list a node sends on connecting (and changes in the first
  5 s), and anything while the node says it shortened the list.
- Text messages to your call sign or to everyone are spoken as "Message from
  ...". The last one can be read in Where am I whether or not Announce is on.

Your own connect, disconnect and failure messages, the time limit, and the
sidetone mute warning are **always spoken**, as before. The plan had put these
under the announcement setting too; they answer your own actions or concern
safety, so the setting covers only what other people do.

## Verified without the Move

| Check | Result |
|---|---|
| Host tests, macOS and Linux, ASan/UBSan | pass (the UI tests run on macOS only) |
| Local ASL3 nodes (`tests/net/run.py`) | 174 checks, 0 failures |
| ARM64 build | glibc 2.34 or newer (Move has 2.35) |

The UI tests cover reconnecting and announcements against a pretend DSP, and
walk every screen checking that each item speaks, that no node number is read as
a whole number and that units are spelled out. The node tests cover the time
limit, text messages, and that a vanished node is reported as "Connection lost",
which is what starts reconnecting.

## Node tests by group
`tests/net/run.py --list` shows the groups; naming some runs only those, for
example `tests/net/run.py call links`. All seven run side by side in about four
and a half minutes; single groups take from half a minute to four and a half.

## Live results (2026-11-30)
Installed on the Move and tried on nodes 2396, 506318 and 55553. Reported as
having "all seemed to have gone well"; the items were not reported one by one.

- Movestar's log shows the time limit ending transmissions at 30 s (three
  times) and at 60 s (once).
- The log shows no lost connection, so reconnecting has not been seen on the
  Move.

## Live checklist
- [ ] Version 0.7.0, and Options in the menu.
- [x] Time limit at 30 s: transmitting stops by itself, with beeps and speech.
- [ ] Reconnect on: turn off Wi-Fi while connected; it reconnects when Wi-Fi
      returns within about four minutes. Try it in the background too.
- [ ] Delete during the wait cancels.
- [ ] Announce on, on a busy node: useful, not too chatty.
- [ ] Announce off: silent about others.
- [ ] A text message to you is spoken (if someone can send one).
- [ ] First trip to the background gives the warning, the second does not.
- [ ] **Screen-reader walkthrough**: every screen, knob and button says what you
      expect.
- [ ] Background volume cut, talking and receiving as before.
