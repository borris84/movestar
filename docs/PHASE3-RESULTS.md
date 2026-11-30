# Phase 3 results

Status 2026-11-29: **version 0.3.0 passed live testing ("that all looks good").**
Transmitting and password entry on the Move do not appear in the log.

## What is in the build
- **Quick connect** (top track button, or the home menu): Recent (last 20),
  Favorites, Enter node, Search.
- **Node card** from any list: Connect or Disconnect, description and location,
  whether the node takes app logins, favorite on/off, rename, step button.
- **Node directory** from allmondb.allstarlink.org (about 42,000 nodes), checked
  once a day for changes. Call signs are shown and spoken with node numbers.
- **Favorites** added, renamed, removed and reordered on the Move, in the same
  `config.json` list Schwung Manager edits. Copy adds the node in hand.
- **Step buttons** 1-16: press to connect; Shift and press saves or clears.
- **Keyboard** of Movestar's own: every key spoken, deletions and cursor moves
  name the character, a keypad for node numbers.
- **Account** on the Move: call sign, password, directory update.

## How it works
- The DSP downloads (certificate verified, only the two fixed addresses) and
  saves files: `config.json` and the password (private to Move's user) are
  replaced in one step.
- The UI searches the directory file itself. Status comes from
  stats.allstarlink.org, only for the node whose card is open, at most once a
  minute per node.
- `src/ui/*.js` are joined into one `ui.js` at build time.

## Differences from the plan
- Wheel and click in the keyboard: click enters the character the wheel picked;
  "Done" is where the wheel rests after typing on pads.
- No autocomplete while typing a call sign; Search covers it.
- Spelling call signs in NATO phonetics is not there yet.

## Passwords and the debug log
Schwung writes everything the screen reader says to `debug.log` when
`debug_log_on` exists, as it does on this Move. Typing a password with speech
therefore records it there character by character. Movestar warns before the
keyboard opens and defaults to backing out. Entering the password in Schwung
Manager avoids this, as does turning debug logging off first.

## Verified off the device

| Check | Result |
|---|---|
| Host tests, macOS and Linux, ASan/UBSan | pass (the UI test runs on macOS only) |
| Local ASL3 node (`tests/net/run.py`) | 75 checks, 0 failures, including reconnecting while connected |
| Live directory download | 42,361 lines; a second request answers "unchanged" |
| Live node status | node 2000 found; unknown node reported as such |
| Search speed in QuickJS on a Mac | load 43 ms, searches under 25 ms (the Move will be several times slower) |
| ARM64 build | glibc 2.34 or newer (Move has 2.35) |
| Install | files on the Move match the build; config and password kept |

## Live test, 2026-11-29

"Reported" is the tester's account, given for the build as a whole.

From Movestar's lines in the Move's log:
- The node directory downloaded on first launch (42,364 lines on the device).
- Calls to 575711 (three times), 55553 and 506317 connected with mu-law and
  received audio; 0 retransmissions on the calls that ended normally, at most 6
  concealed frames per call.
- Connecting to another node while connected or still calling worked.
- Three node status lookups and six settings saves succeeded.
- No download, status or save failure.

Not seen in the log: a transmission with this build, and a password saved from
the Move.

## Checklist
- [x] First launch fetches the directory (log).
- [x] Connecting from the new screens (log, reported).
- [x] Screens, favorites, step buttons, search and keyboard (reported: "that all
      looks good"; no item-by-item detail).
- [ ] Password entry on the Move, then a successful connection.
- [ ] Talking with this build.
