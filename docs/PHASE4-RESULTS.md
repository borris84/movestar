# Phase 4 results

Status 2026-11-29: **version 0.4.0 passed live testing**, with one change asked
for: call signs spoken whole (below).

## What is in the build

| Control | Screen or action |
|---|---|
| Track button 2 | Connected nodes: everyone linked to your node, with call signs; app users by call sign; monitor and connecting marked. Click a node for its card |
| Track button 3 | Statistics: node, codec, link count, time connected and transmitting, audio and total data up and down, packets, lost, late, resent, receive buffer, round trip, totals since Movestar started |
| Track button 4 | DTMF keypad on the left pads; each digit is sent at once |
| Sample | Where am I: speaks node, codec and link count, then who is talking |
| Mute | Silences the node locally; the call and local sounds carry on |
| Undo | Reconnects to the last node |

All of these are also under **Link** in the home menu.

## How "who is talking" works
Asking sends app_rpt's keying query, which every node linked to yours receives
and answers. Movestar asks only when you do (Talking, or Sample), and at most
once every 10 seconds.

- A node reports **its own radio receiver**. Someone transmitting through an app
  is not reported by any node.
- The answer also says which node was keyed most recently.

## Verified off the device

| Check | Result |
|---|---|
| Host tests, macOS and Linux, ASan/UBSan | pass (the UI test runs on macOS only) |
| Local ASL3 nodes (`tests/net/run.py`, now two linked hubs) | 94 checks, 0 failures |
| DTMF `*3 1998` then `*1 1998` | the node linked to, then dropped, the second node; the link list followed |
| Talker query | both nodes answered; a second query within 10 s was held back |
| Statistics | audio and wire byte counts, round trip, times; kept after disconnect |
| Mute | silence while muted, audio after |
| Large link list | 23 kB list received whole (scripted far end) |
| ARM64 build | glibc 2.34 or newer (Move has 2.35) |
| Install | Movestar was not loaded; files on the Move match the build |

Not covered off the device: a real keyed radio answering the talker query, and a
large hub on the live network.

## Left for later phases
- Spoken announcements of nodes connecting and disconnecting (off by default),
  and node text messages: Phase 7.
- Incoming volume on + and -, and the knobs: Phase 5.

## Live test, 2026-11-29

From Movestar's lines in the Move's log:
- Calls to 506318 and 575711 with mu-law; 0 failures, 0 retransmissions, at most
  10 concealed frames per call.
- Three transmissions, 23 DTMF digits sent and two talker queries.

Reported: "everything here looks good" apart from the speech below; no
item-by-item detail.

## Speech: call signs
Reported: spelled out letter by letter, call signs were pronounced oddly. The
speech engine does best with a call sign as **one capitalised word**. Changed:
call signs (directory, favorite names, app users, account) are now spoken that
way, including those typed in lower case. Node numbers are still read digit by
digit, and typing on the keyboard still speaks each character.

- [x] Call signs sound right on the Move (reported).

## Checklist
- [x] Connected nodes, statistics, talker query, DTMF, new buttons (log shows
      DTMF and queries; reported good overall).
- [x] Talking and receiving (log, reported).
