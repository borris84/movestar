# Movestar

An [AllStarLink](https://www.allstarlink.org/) client for Ableton Move, running
as a [Schwung](https://github.com/charlesvestal/schwung) tool. Connect to a node,
listen while you use Move, and talk. Everything is spoken by Schwung's screen
reader, including the knobs.

## You need
- An Ableton Move with Schwung 1.9.2 or later.
- An amateur radio license, and an AllStarLink portal account (call sign and
  password).
- A node that accepts app logins (AllStarLink App Authentication).

## Install
1. Quit Movestar if it is running (Shift+Back).
2. Open Schwung Manager at `http://move.local:7700`, then **Modules**.
3. Open **Install Custom Module**, enter `borris84/movestar` under
   **From GitHub URL**, and choose **Install from GitHub**.
4. Restart Move if the manager asks.

Update the same way. Your account, favorites and settings are kept.

Open Movestar from Move's tools, then set your call sign and password under
**Account**, or on the Movestar settings page in Schwung Manager.

## What it does
- Quick connect: recent nodes, favorites, node number entry and a search of the
  node directory. Sixteen saved nodes on the step buttons.
- Talk with Play or the bottom pads, each latching, momentary or off. A time
  limit, and tones that are never transmitted.
- Codecs: SLIN16, G.722, Opus, mu-law, ADPCM and GSM, with your own order of
  preference. SLIN16, G.722 and Opus start off, so mu-law is asked for first;
  turn them on under **Codecs** for nodes that accept them. Many accept only
  mu-law.
- Audio processing both ways: noise removal, gain, three-band EQ, compressor,
  automatic gain for incoming audio, and a limiter on the microphone that cannot
  be switched off. Sidetone through headphones.
- Connected nodes, who is talking, statistics and a DTMF keypad.
- Recording to WAV files in Move's samples, saving the last few minutes after
  the fact, and replaying the last transmission.
- Stays connected in the background, with an optional volume drop,
  reconnecting after a lost connection, and spoken announcements.
- A page in Schwung Manager (**Remote UI**, then **Tool**, while Movestar runs)
  showing the connection and editing favorites.

## Controls
| Control | Does |
|---|---|
| Jog, click | Choose an item; change or run it |
| Play, bottom pads | Talk |
| Delete | Disconnect |
| Track buttons, top down | Quick connect, connected nodes, statistics, DTMF |
| Step buttons | Connect to a saved node; with Shift, save or clear one |
| Sample | Where am I |
| Mute | Silence the node |
| Record, Capture, Loop | Record; save what you just heard; replay the last transmission |
| Shift+Loop | Replay the last transmission on the air, as one of yours |
| Undo | Reconnect |
| Copy | Add a favorite |
| + and - | Volume |
| Knobs | Touch to hear what one does, turn to set it |
| Back | Previous menu; from the first menu, background |
| Shift+Back | Quit |

Movestar's help, in Schwung's help screens, covers the rest.

## Limits
- Schwung can keep only one tool's audio running, so opening another tool
  disconnects Movestar.
- Opus is included but has not been tried against a node.
- Line input has not been tested.

## Safety and privacy
- Schwung Manager has no login. Use your Move only on networks you trust.
- The password is saved encrypted, usable only on your Move. That does not
  protect it from someone who can run software on the Move.
- With Schwung debug logging on, the log records everything the screen reader
  says, including each character of a password as you type it. Turn logging off
  first.
- You are responsible for what you transmit and record.

## Building
Docker is needed.

```sh
./scripts/build.sh              # dist/movestar-module.tar.gz
./scripts/install.sh            # build and copy to ableton@move.local
./scripts/test.sh               # host tests; --linux to run them in Docker
python3 -I tests/net/run.py     # calls to ASL3 nodes in Docker; --list for groups
```

To release, set the version in `src/module.json`, commit, and push a matching
tag such as `v0.9.0`.

The design is in [PLAN.md](PLAN.md); test results are in [docs](docs).

## License
MIT, see [LICENSE](LICENSE). Bundled third-party code keeps its own licenses,
listed in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
