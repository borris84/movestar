# Phase 8: web page, control lock, password at rest

Version 0.8.0.

## What is new

### Web page
Schwung Manager (`http://move.local:7700`) → Remote UI → Tool, while Movestar is
running.

- **Connection:** what is happening, node, call sign, codec, time, whether it is
  transmitting, receiving, muted, recording or in the background, and the
  connected nodes. Only a change of connection is announced.
- **Favorites:** add by number, search the node directory, rename, move with
  buttons or drag, remove with undo. Changes made on the Move appear within a
  few seconds, and an edit starts from the file as it is at that moment.
- Node numbers are read digit by digit.
- It cannot connect or transmit.

Call sign and password stay on the settings page (Modules → Movestar), which also
still has the favorites as text.

### Control lock
Movestar obeys only writes that carry a code made at each launch, which its own
screen reads and web pages cannot. Anything else is ignored and counted
(`refused` in the web page's data).

### Password at rest
Saved encrypted, usable only on this Move. A password entered on the settings
page is encrypted within about a second if Movestar is running, otherwise at its
next launch. The settings page still shows it as set. If it cannot be opened (a
copy from another device), connecting says "Enter the password again".

This is not protection against someone who can run code on the Move.

## Verified without the Move

| Check | Result |
|---|---|
| Host tests, macOS and Linux, ASan/UBSan | pass (screen and web tests run on macOS only) |
| SHA-256 and HMAC against published values; tampering, wrong device | pass |
| Local ASL3 nodes (`tests/net/run.py`) | 174 checks, 0 failures |
| ARM64 build | glibc 2.34 or newer (Move has 2.35) |

The web page's automated test runs against a stand-in for the browser and the
manager.

## Live results (2026-11-30)
Reported: connecting, talking, recording and settings, the web page with a screen
reader including editing favorites, and saving the password on the settings page
all "look OK".

- Movestar's log shows the saved password sealed at launch, and sealed again
  after it was saved on the settings page, with login succeeding after each.
- The password file on the Move is sealed and private (mode 0600).
- While connected, two mute commands sent from the web, one without the code and
  one with a wrong code, were counted as refused and did nothing. The values the
  web is given held no code.

## Live checklist
- [x] Version 0.8.0. Connect, talk, record and change settings as before (all of
      these now go through the lock).
- [x] The password already saved is encrypted at launch, and login still works.
- [x] Enter the password on the settings page while Movestar runs, then connect.
- [ ] Enter the password on the Move, then connect.
- [ ] The Tool tab shows the Movestar page, and follows connect and disconnect.
- [ ] Add, rename, move, remove and undo favorites on the page; the Move shows
      them. A favorite added on the Move appears on the page.
- [ ] Search on the page, and add a result.
- [x] The page works with your screen reader.
- [x] A command sent from the web without the code is refused.
