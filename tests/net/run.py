#!/usr/bin/env python3
"""End-to-end test of the plugin against a real AllStarLink node in Docker.

    tests/net/run.py            (needs Docker; about two minutes)

The login token is checked locally by the node, so no AllStarLink account or
network access is involved once the images are built."""
import array
import math
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, "build", "net")
NODE, CLIENT, NET = "mv-test-node", "mv-test-client", "mv-test-net"
TOKEN = "0123456789abcdef" * 4
CEILING = 32768 * 10 ** (-5 / 20)
failures = []

# Builds the test client inside the Linux build container.
COMPILE = """set -euo pipefail
OPUS="$(./scripts/deps.sh)"
O=build/net/obj
mkdir -p $O
for f in third_party/gsm/src/*.c; do
  gcc -O2 -w -DSASR -DNeedFunctionPrototypes=1 -Ithird_party/gsm/inc -c $f -o $O/gsm_$(basename $f .c).o
done
for f in third_party/g722/*.c; do
  gcc -O2 -w -Ithird_party/g722 -c $f -o $O/$(basename $f .c).o
done
SRC=""
for n in plugin engine ptt cue iax2 md5 ulaw jitter limiter resample resolve choice codec adpcm \\
    store appauth json childproc; do
  SRC="$SRC src/dsp/$n.c"
done
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -Isrc/dsp -isystem third_party/g722 \\
  -isystem third_party/gsm/inc -isystem $OPUS/include/opus tests/net/client.c \\
  tests/host/fake_dialer.c $SRC $O/*.o $OPUS/lib/libopus.a -o build/net/client \\
  -lpthread -lm -lresolv
"""


def sh(*args, check=True, quiet=True):
    r = subprocess.run(args, capture_output=True, text=True)
    if check and r.returncode:
        sys.exit(f"command failed: {' '.join(args)}\n{r.stdout}{r.stderr}")
    return r.stdout + r.stderr


def ast(command):
    return sh("docker", "exec", NODE, "asterisk", "-rx", command, check=False)


def check(name, ok, detail=""):
    print(f"  {'ok  ' if ok else 'FAIL'} {name}" + (f"  [{detail}]" if detail else ""), flush=True)
    if not ok:
        failures.append(name)


class Client:
    revision = 0

    def __init__(self, ip, token=TOKEN):
        sh("docker", "rm", "-f", CLIENT, check=False)
        self.log = open(os.path.join(OUT, "client.log"), "a")
        self.p = subprocess.Popen(
            ["docker", "run", "-i", "--rm", "--name", CLIENT, "--network", NET,
             "-e", f"MV_TEST_NODE_HOST={ip}", "-e", "MV_TEST_NODE_PORT=4569",
             "-e", f"MV_TEST_TOKEN={token}", "-e", "MV_TEST_CALL=N0CALL",
             "-v", f"{OUT}:/out", "movestar-builder", "/out/client"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log, text=True)

    def cmd(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        reply = self.p.stdout.readline().strip()
        return dict(kv.split("=", 1) for kv in reply.split(";") if "=" in kv)

    def get(self, key):
        self.p.stdin.write(f"get {key}\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().rstrip("\n")

    def config(self, codecs):
        """Codec list in priority order; key sounds on, end sound off."""
        Client.revision += 1
        return self.cmd(f"config {Client.revision}|1|0,-20,2,-20|{codecs}")

    def until(self, pred, seconds):
        end = time.time() + seconds
        s = {}
        while time.time() < end:
            s = self.cmd("run 200")
            if pred(s):
                return s
        return s

    def close(self):
        try:
            self.cmd("quit")
            self.p.wait(20)
        except Exception:
            self.p.kill()


def links():
    for line in ast("rpt xnode 1999").splitlines():
        if line.startswith("RPT_ALINKS="):
            return line.split("=", 1)[1]
    return "?"


def link_channel():
    for line in ast("core show channels concise").splitlines():
        if line.startswith("IAX2/"):
            return line.split("!")[0]
    return None


def samples(path):
    a = array.array("h")
    with open(path, "rb") as f:
        data = f.read()
    a.frombytes(data[: len(data) // 2 * 2])
    return a


def tone_level(x, hz, rate):
    re = sum(v * math.cos(2 * math.pi * hz * i / rate) for i, v in enumerate(x))
    im = sum(v * math.sin(2 * math.pi * hz * i / rate) for i, v in enumerate(x))
    return 2 * math.hypot(re, im) / max(1, len(x))


def loud_span(x, rate, threshold=1000):
    """Samples between the first and last 20 ms block louder than threshold."""
    step = rate // 50
    loud = [i for i in range(0, len(x) - step, step)
            if max(abs(v) for v in x[i:i + step]) > threshold]
    return x[loud[0]:loud[-1] + step] if loud else array.array("h")


def main():
    os.makedirs(OUT, exist_ok=True)
    open(os.path.join(OUT, "client.log"), "w").close()
    print("building images and the test client")
    sh("docker", "build", "-q", "-t", "movestar-builder", "-f",
       f"{ROOT}/scripts/Dockerfile", f"{ROOT}/scripts")
    sh("docker", "build", "-q", "-t", "asl3-movestar-test", f"{ROOT}/tests/net/node")
    with open(os.path.join(OUT, "compile.sh"), "w") as f:
        f.write(COMPILE)
    sh("docker", "run", "--rm", "-v", f"{ROOT}:/build", "-w", "/build",
       "-u", f"{os.getuid()}:{os.getgid()}", "movestar-builder", "bash", "build/net/compile.sh")

    sh("docker", "rm", "-f", NODE, CLIENT, check=False)
    sh("docker", "network", "rm", NET, check=False)
    sh("docker", "network", "create", "--internal", NET)
    sh("docker", "run", "-d", "--name", NODE, "--network", NET, "-v", f"{OUT}:/out",
       "asl3-movestar-test")
    try:
        for _ in range(60):
            if "RPT_ALINKS" in ast("rpt xnode 1999"):
                break
            time.sleep(1)
        else:
            sys.exit("node did not start:\n" + sh("docker", "logs", NODE, check=False)[-3000:])
        ip = sh("docker", "inspect", "-f",
                "{{range .NetworkSettings.Networks}}{{.IPAddress}}{{end}}", NODE).strip()
        run_tests(ip)
        sh("docker", "rm", "-f", CLIENT, check=False)
        sh("docker", "restart", NODE)  # a clean node, with all its codecs
        for _ in range(60):
            if "RPT_ALINKS" in ast("rpt xnode 1999"):
                break
            time.sleep(1)
        link_tests(ip)
        codec_tests(ip)
    finally:
        with open(os.path.join(OUT, "node.log"), "w") as f:
            f.write(sh("docker", "logs", NODE, check=False))
        sh("docker", "rm", "-f", NODE, CLIENT, check=False)
        sh("docker", "network", "rm", NET, check=False)
    print(f"\n{len(failures)} failure(s)" + (": " + ", ".join(failures) if failures else ""))
    sys.exit(1 if failures else 0)


# name, node's name for the format, sample rate of the node's recording
CODECS = [("slin16", "slin16", 16000), ("g722", "g722", 16000), ("ulaw", "ulaw", 8000),
          ("adpcm", "adpcm", 8000), ("gsm", "gsm", 8000)]


def node_format():
    """The codec Asterisk says our call is using."""
    chan = link_channel()
    if not chan:
        return "?"
    for line in ast(f"core show channel {chan}").splitlines():
        if "NativeFormats" in line:
            return line.split(":", 1)[1].strip()
    return "?"


def tone_file(name, hz, rate, seconds=3):
    t = array.array("h", (int(8000 * math.sin(2 * math.pi * hz * i / rate))
                          for i in range(rate * seconds)))
    with open(os.path.join(OUT, name), "wb") as f:
        t.tofile(f)


def transmit_tone(c, hz, key, rate, tag):
    """Key for two seconds with a loud tone; return what the node received."""
    ext = "sln16" if rate == 16000 else "sln"
    path = os.path.join(OUT, f"{tag}.{ext}")
    try:
        os.remove(path)
    except OSError:
        pass
    chan = link_channel()
    ast(f"mixmonitor start {chan} /out/{tag}.mix.wav,r(/out/{tag}.{ext})")
    c.cmd(f"mic {hz} 32000")
    c.cmd(f"key {key}")
    c.cmd("run 2200")
    c.cmd("key 0")
    c.cmd("run 900")
    ast(f"mixmonitor stop {chan}")
    c.cmd("run 300")
    return loud_span(samples(path), rate) if os.path.exists(path) else array.array("h")


def hear(c, name, hz=440):
    """Have the node play a tone; return the best level and purity heard, and how
    many half seconds were clean."""
    c.cmd("run 6000")  # courtesy tones and telemetry first
    c.cmd("rec /out/speaker.raw")
    ast(f"rpt playback 1999 /out/{name}")
    for _ in range(56):
        c.cmd("run 250")
    c.cmd("rec off")
    x = samples(os.path.join(OUT, "speaker.raw"))
    step, best, purity, clean = 22050, 0.0, 0.0, 0
    for i in range(0, len(x) - step + 1, step):
        seg = x[i:i + step]
        level = tone_level(seg, hz, 44100)
        total = math.sqrt(2 * sum(v * v for v in seg) / len(seg))
        if level > 2000 and level > total * 0.95:
            clean += 1
        if level > best:
            best, purity = level, level / max(total, 1)
    return best, purity, clean


def link_tests(ip):
    print("linked nodes, talker query, DTMF, statistics and mute")
    c = Client(ip)
    c.config("ulaw")
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1", 30)
    check("connects", s.get("ready") == "1", s.get("msg"))
    c.cmd("run 1500")
    check("the node has no other links yet", c.get("links").endswith("|"), c.get("links"))

    # *3 <node>: connect in transceive mode, entered as DTMF from our app link
    for digit in "*31998":
        c.cmd(f"dtmf {digit}")
        c.cmd("run 250")
    s = c.until(lambda s: "1998" in c.get("links"), 15)
    check("DTMF command makes the node link to 1998", "T1998" in c.get("links"),
          f"{c.get('links')} / {ast('rpt nodes 1999').split()[-1:]}")
    check("status says the list changed", int(c.cmd("run 100").get("ls", "0")) > 0)

    c.cmd("run 4000")  # the connection announcements
    c.cmd("who 1")
    s = c.until(lambda s: s.get("wq") == "1", 8)
    answers = dict((a.split(",")[0], a.split(",")[1:]) for a in c.get("who").split(";") if a)
    check("talker query finishes", s.get("wr") == "1", s.get("wr"))
    check("both nodes answer", {"1999", "1998"} <= set(answers), c.get("who"))
    check("neither radio is keyed", all(a[0] == "0" for a in answers.values()), c.get("who"))
    c.cmd("who 2")
    s = c.until(lambda s: s.get("wq") == "2", 3)
    check("asking again at once is refused, earlier answers kept",
          s.get("wr") == "2" and "1998" in c.get("who"), f"{s.get('wr')} {c.get('who')}")

    c.cmd("mic 700 20000")
    c.cmd("key 900")
    c.cmd("run 2000")
    c.cmd("key 0")
    c.cmd("run 1000")
    ast("rpt playback 1999 /out/t440")
    c.cmd("run 6000")
    stats = dict(kv.split("=") for kv in c.get("stats").split(";"))
    up, down = int(stats["au"]), int(stats["ad"])
    check("counts audio sent", 12000 < up < 20000, f"{up} bytes for 2 s of mu-law")
    check("counts audio received", down > 16000, f"{down} bytes")
    check("wire totals include headers",
          int(stats["wu"]) > up + 28 * int(stats["pu"]) and int(stats["wd"]) > down,
          f"{stats['wu']} up, {stats['wd']} down")
    check("measures the round trip", 0 <= int(stats["rtt"]) < 500, stats["rtt"])
    check("times the connection and transmission",
          int(stats["secs"]) > 15 and stats["txs"] in ("1", "2"),
          f"{stats['secs']} s, {stats['txs']} s keyed")

    s = c.cmd("mute 1")
    check("reports mute", s.get("mu") == "1")
    c.cmd("run 5000")
    c.cmd("rec /out/speaker.raw")
    ast("rpt playback 1999 /out/t440")
    for _ in range(40):
        c.cmd("run 250")
    c.cmd("rec off")
    peak = max((abs(v) for v in samples(os.path.join(OUT, "speaker.raw"))[22050:]), default=0)
    check("muted: nothing from the node", peak < 50, f"peak {peak}")
    c.cmd("mute 0")
    level, ratio, windows = hear(c, "t440")
    check("unmuted: heard again", windows >= 3, f"{windows} clean half seconds")

    for digit in "*11998":
        c.cmd(f"dtmf {digit}")
        c.cmd("run 250")
    s = c.until(lambda s: "1998" not in c.get("links"), 45)
    check("DTMF command drops the link again", "1998" not in c.get("links"), c.get("links"))

    c.cmd("disconnect")
    c.cmd("run 1500")
    check("the list is cleared on disconnect", c.get("links").endswith("|"), c.get("links"))
    kept = dict(kv.split("=") for kv in c.get("stats").split(";"))
    check("figures stay readable afterwards, and in the totals",
          int(kept["au"]) == up and int(kept["tu"]) == int(kept["wu"]),
          f"{kept['au']} {kept['tu']} {kept['wu']}")
    c.close()


def codec_tests(ip):
    tone_file("t440.sln", 440, 8000)
    key = 100
    c = Client(ip)
    for name, node_name, rate in CODECS:
        print(f"codec {name}")
        c.config(name)
        c.cmd("connect 1999")
        s = c.until(lambda s: s.get("ready") == "1", 30)
        check("connects with it", s.get("ready") == "1" and s.get("codec") == name,
              f"{s.get('codec')} {s.get('msg')}")
        check("the node agrees", node_name in node_format(), node_format())
        c.cmd("run 4000")  # let the greeting and courtesy tones finish

        key += 1
        got = transmit_tone(c, 700, key, rate, f"tx700_{name}")
        seconds = len(got) / rate
        check("node received the over", 1.8 < seconds < 2.35, f"{seconds:.2f} s")
        if got:
            mid = got[rate // 2: rate * 3 // 2]
            level = tone_level(mid, 700, rate)
            peak = max(abs(v) for v in got)
            db = 20 * math.log10(peak / 32768)
            check("700 Hz arrived", level > CEILING * 0.4, f"{level:.0f}")
            check("never above -5 dBFS at the node", db <= -4.99, f"{db:.2f} dBFS")
        for hz in (5000, 6000):
            key += 1
            got = transmit_tone(c, hz, key, rate, f"tx{hz}_{name}")
            middle = got[rate // 2: rate * 3 // 2] if got else array.array("h")
            if name == "slin16":
                level = tone_level(middle, hz, rate) if middle else 0
                check(f"wideband: {hz} Hz leaves us", level > CEILING * 0.6, f"{level:.0f}")
            elif name == "g722":
                # app_rpt runs at 8 kHz, so the node keeps only G.722's lower
                # band and what is above 4 kHz folds back. Measured, not judged.
                alias = tone_level(middle, 8000 - hz, rate) if middle else 0
                print(f"  note {hz} Hz reaches the node as {8000 - hz} Hz at "
                      f"{20 * math.log10(alias / CEILING + 1e-9):.0f} dB")
            else:
                worst = max((abs(v) for v in got[rate // 4:-rate // 4]), default=0)
                check(f"narrowband: {hz} Hz removed, no alias", worst < 200, f"peak {worst}")

        level, ratio, windows = hear(c, "t440")
        check("hears the node cleanly", windows >= 3,
              f"{windows} clean half seconds, level {level:.0f}, purity {ratio:.2f}")
        c.cmd("disconnect")
        c.until(lambda s: s.get("link") == "0", 5)
    c.close()

    print("priority, and falling back when a codec is refused")
    c = Client(ip)
    c.config("g722,ulaw")
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1", 30)
    check("priority beats the node's own order", s.get("codec") == "g722", s.get("codec"))
    c.cmd("disconnect")
    c.until(lambda s: s.get("link") == "0", 5)
    sh("docker", "exec", NODE, "sed", "-i", "/^allow = g722/d; /^allow = slin16/d",
       "/etc/asterisk/iax.conf")
    ast("iax2 reload")
    time.sleep(2)
    c.config("slin16,g722,ulaw")
    t0 = time.time()
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1" or (s.get("link") == "0" and s.get("msg")), 30)
    first = time.time() - t0
    check("falls back to a codec the node takes", s.get("codec") == "ulaw",
          f"{s.get('codec')} {s.get('msg')} after {first:.1f} s")
    c.cmd("disconnect")
    c.until(lambda s: s.get("link") == "0", 5)
    c.cmd("run 1500")
    log = open(os.path.join(OUT, "client.log")).read()
    before = log.count("refused")
    t0 = time.time()
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1", 30)
    second = time.time() - t0
    log = open(os.path.join(OUT, "client.log")).read()
    check("remembers the refusals", s.get("codec") == "ulaw" and log.count("refused") == before,
          f"{second:.1f} s, then {first:.1f} s")
    c.cmd("disconnect")
    c.until(lambda s: s.get("link") == "0", 5)
    c.config("g722,slin16")
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("link") == "0" and s.get("msg") not in ("", "Disconnected"), 30)
    check("says when the node takes none of them",
          s.get("msg") == "Node accepts none of your codecs" and s.get("failed") == "1",
          s.get("msg"))
    c.close()


def run_tests(ip):
    print("login and connect")
    c = Client(ip)
    c.config("ulaw")
    c.cmd("run 200")
    t0 = time.time()
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1", 30)
    check("connects and becomes ready", s.get("ready") == "1",
          f"{time.time() - t0:.1f} s, {s.get('msg')}")
    c.cmd("run 2000")
    check("node lists us as a link", "N0CALL" in links(), links())
    check("node sees us unkeyed", links().endswith("U"), links())

    print("transmit")
    chan = link_channel()
    check("node has our channel", bool(chan), str(chan))
    for f in ("rx.wav", "mix.wav"):
        try:
            os.remove(os.path.join(OUT, f))
        except OSError:
            pass
    ast(f"mixmonitor start {chan} /out/mix.wav,r(/out/rx.sln)")
    c.cmd("mic 700 32000")       # far louder than the limiter ceiling
    c.cmd("run 500")             # not keyed: must not be sent
    c.cmd("key 1")
    s = c.cmd("run 1000")
    check("reports transmitting", s.get("tx") == "3", s.get("tx"))
    check("node sees us keyed", links().endswith("K"), links())
    c.cmd("run 2000")
    c.cmd("key 0")
    c.cmd("run 100")
    keyed_after = links()
    c.cmd("run 200")
    check("node unkeys promptly", links().endswith("U"), f"{keyed_after} then {links()}")
    c.cmd("run 800")
    ast(f"mixmonitor stop {chan}")
    c.cmd("run 300")
    rx = samples(os.path.join(OUT, "rx.sln"))
    voiced = loud_span(rx, 8000)
    seconds = len(voiced) / 8000
    # 3 s keyed, less the 90 ms tone and guard and the frame the node mutes
    check("node received the over", 2.7 < seconds < 3.05, f"{seconds:.2f} s of audio")
    if voiced:
        peak = max(abs(v) for v in rx)
        check("never above -5 dBFS at the node", peak <= CEILING + 1,
              f"peak {20 * math.log10(peak / 32768):.2f} dBFS")
        mid = voiced[4000:12000]
        want = tone_level(mid, 700, 8000)
        check("the 700 Hz mic tone arrived", want > CEILING * 0.85, f"{want:.0f}")
        for hz in (1000, 600):
            got = tone_level(voiced[:1600], hz, 8000)
            check(f"no {hz} Hz cue tone in the transmission", got < want * 0.02, f"{got:.0f}")

    print("limits on staying keyed")
    c.cmd("key 2")
    c.cmd("run 800")
    s = c.cmd("parked 1")
    s = c.cmd("run 600")
    check("background releases the key", s.get("tx") == "0" and s.get("why") == "2",
          f"tx {s.get('tx')} why {s.get('why')}")
    check("node unkeyed after background", links().endswith("U"), links())
    s = c.cmd("parked 0")
    s = c.cmd("run 600")
    check("the old press does not key again", s.get("tx") == "0", s.get("tx"))
    c.cmd("key 3")
    c.cmd("run 600")
    c.cmd("stall 1")
    s = c.cmd("run 2500")
    check("a stalled UI releases the key", s.get("tx") == "0" and s.get("why") == "3",
          f"tx {s.get('tx')} why {s.get('why')}")
    check("node unkeyed after stall", links().endswith("U"), links())
    c.cmd("stall 0")
    c.cmd("key 0")

    print("receive")
    n = 8000 * 3
    tone = array.array("h", (int(8000 * math.sin(2 * math.pi * 440 * i / 8000)) for i in range(n)))
    with open(os.path.join(OUT, "tone.sln"), "wb") as f:
        tone.tofile(f)
    c.cmd("run 4000")            # let courtesy tones finish
    c.cmd("rec /out/speaker.raw")
    ast("rpt playback 1999 /out/tone")
    seen_rx = False
    for _ in range(40):
        s = c.cmd("run 250")
        seen_rx = seen_rx or s.get("rx") == "1"
    c.cmd("rec off")
    spk = samples(os.path.join(OUT, "speaker.raw"))
    got = loud_span(spk, 44100)
    check("shows the node talking", seen_rx)
    check("then shows it stopped", s.get("rx") == "0", s.get("rx"))
    if got:
        seg = got[44100 // 2: 44100 * 2]
        level = tone_level(seg, 440, 44100)
        total = math.sqrt(2 * sum(v * v for v in seg) / len(seg))
        check("heard the node's 440 Hz audio", level > 2000, f"{level:.0f}")
        check("cleanly (no gaps or distortion)", level > total * 0.97,
              f"tone {level:.0f} of {total:.0f}")
    else:
        check("heard the node's audio", False, "silence")

    print("connecting again while connected (a step button)")
    before = link_channel()
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("link") != "4", 3)
    s = c.until(lambda s: s.get("ready") == "1", 30)
    check("the new call becomes ready", s.get("ready") == "1", s.get("msg"))
    channels = [line.split("!")[0] for line in ast("core show channels concise").splitlines()
                if line.startswith("IAX2/")]
    check("the old call is gone", len(channels) == 1 and channels[0] != before,
          f"{before} then {channels}")

    print("keepalive and disconnect")
    s = c.cmd("run 25000")
    check("still connected after 25 s idle", s.get("ready") == "1", s.get("msg"))
    c.cmd("disconnect")
    s = c.cmd("run 1500")
    check("disconnects", s.get("link") == "0" and s.get("failed") == "0", s.get("msg"))
    check("node dropped the link", "N0CALL" not in links(), links())

    print("reconnect, then the node hangs up")
    c.cmd("connect 1999")
    c.until(lambda s: s.get("ready") == "1", 30)
    c.cmd("run 500")
    ast(f"channel request hangup {link_channel()}")
    s = c.until(lambda s: s.get("link") == "0", 5)
    check("notices the node hanging up", s.get("msg") == "Disconnected by node", s.get("msg"))

    print("unload while connected")
    c.cmd("connect 1999")
    c.until(lambda s: s.get("ready") == "1", 30)
    c.cmd("run 500")
    c.close()
    time.sleep(1)
    check("unloading leaves no link behind", "N0CALL" not in links() and not link_channel(),
          links())

    print("bad token")
    c = Client(ip, token="f" * 64)
    c.config("ulaw")
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("link") == "0" and s.get("msg"), 30)
    check("refused cleanly", s.get("failed") == "1" and "refused" in s.get("msg", ""), s.get("msg"))
    check("no link for a bad token", "N0CALL" not in links(), links())
    c.close()

    print("node requiring a call token")
    sh("docker", "exec", NODE, "sed", "-i", "s/^requirecalltoken = no/requirecalltoken = yes/",
       "/etc/asterisk/iax.conf")
    ast("iax2 reload")
    time.sleep(2)
    c = Client(ip)
    c.config("ulaw")
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1", 30)
    check("connects with a call token", s.get("ready") == "1", s.get("msg"))

    print("node vanishes")
    c.cmd("key 9")
    c.cmd("run 500")
    sh("docker", "pause", NODE)
    try:
        t0 = time.time()
        s = c.until(lambda s: s.get("link") == "0", 60)
        check("detects the lost connection", s.get("msg") == "Connection lost",
              f"{s.get('msg')} after {time.time() - t0:.0f} s")
        check("and stops transmitting", s.get("tx") == "0", s.get("tx"))
    finally:
        sh("docker", "unpause", NODE)
    c.close()


if __name__ == "__main__":
    main()
