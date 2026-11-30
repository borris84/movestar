#!/usr/bin/env python3
"""End-to-end test of the plugin against a real AllStarLink node in Docker.

    tests/net/run.py                       every group, side by side
    tests/net/run.py reconnect recording   only those
    tests/net/run.py --list                what the groups cover
    tests/net/run.py --jobs 1              one group at a time

Needs Docker. Each group has a node, a network and an output folder
(build/net/<group>) of its own, so any of them can run alone. The login token is checked locally by the node, so no AllStarLink account or
network access is involved once the images are built."""
import argparse
import array
import concurrent.futures
import math
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.join(ROOT, "build", "net")
# set by run_group for the group being run
OUT = NODE = CLIENT = NET = None
TOKEN = "0123456789abcdef" * 4
CEILING = 32768 * 10 ** (-5 / 20)
failures = []

# Builds the test client inside the Linux build container.
COMPILE = """set -euo pipefail
OPUS="$(./scripts/deps.sh)"
RNN="$(./scripts/deps.sh "" rnnoise)"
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
    store secret appauth json childproc chain levels recorder; do
  SRC="$SRC src/dsp/$n.c"
done
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -Isrc/dsp -isystem third_party/g722 \\
  -isystem third_party/gsm/inc -isystem $OPUS/include/opus -isystem $RNN/include \\
  tests/net/client.c tests/host/fake_dialer.c $SRC $O/*.o $OPUS/lib/libopus.a \\
  $RNN/lib/librnnoise.a -o build/net/client \\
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
    volume = 0

    def __init__(self, ip, token=TOKEN, name=None, call="N0CALL", module="/tmp"):
        name = name or CLIENT
        sh("docker", "rm", "-f", name, check=False)
        self.log = open(os.path.join(OUT, "client.log"), "a")
        self.p = subprocess.Popen(
            ["docker", "run", "-i", "--rm", "--name", name, "--network", NET,
             "-e", f"MV_TEST_NODE_HOST={ip}", "-e", "MV_TEST_NODE_PORT=4569",
             "-e", f"MV_TEST_TOKEN={token}", "-e", f"MV_TEST_CALL={call}",
             "-e", f"MV_TEST_MODULE_DIR={module}",
             "-v", f"{OUT}:/out", "-v", f"{BUILD}/client:/client:ro",
             "movestar-builder", "/client"],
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

    def config(self, codecs, limit=180):
        """Codec list in priority order; key sounds on, end sound off; the longest
        transmission in seconds."""
        Client.revision += 1
        return self.cmd(
            f"config {Client.revision}|12,{self.volume}|0,-20,2,-20|{codecs}|{limit}")

    def proc(self, tx=None, rx=None, side=0, duck=1):
        """Processing settings; tx and rx override fields of an all-off chain."""
        def chain(changes):
            c = dict(denoise=0, gain=0, eq=0, lf=120, lg=0, mf=1000, mg=0, mq=1, hf=3000, hg=0,
                     comp=0, th=-20, ratio=3, att=10, rel=150, mk=0, agc=0, agct=-18, agcm=20,
                     lim=0, ceil=-3)
            c.update(changes or {})
            return ",".join(str(v) for v in c.values())
        Client.revision += 1
        s = self.cmd(f"proc {Client.revision}|{chain(tx)}|{chain(rx)}|{side},-6|{duck}")
        return self.cmd("run 100") if s.get("prc") == str(Client.revision) else s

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


def build():
    os.makedirs(BUILD, exist_ok=True)
    print("building images and the test client", flush=True)
    sh("docker", "build", "-q", "-t", "movestar-builder", "-f",
       f"{ROOT}/scripts/Dockerfile", f"{ROOT}/scripts")
    sh("docker", "build", "-q", "-t", "asl3-movestar-test", f"{ROOT}/tests/net/node")
    with open(os.path.join(BUILD, "compile.sh"), "w") as f:
        f.write(COMPILE)
    sh("docker", "run", "--rm", "-v", f"{ROOT}:/build", "-w", "/build",
       "-u", f"{os.getuid()}:{os.getgid()}", "movestar-builder", "bash", "build/net/compile.sh")


def remove_containers():
    sh("docker", "rm", "-f", NODE, CLIENT, CLIENT + "-other", check=False)
    sh("docker", "network", "rm", NET, check=False)


def run_group(name):
    """One group against a fresh node; exits 1 if any check fails."""
    global OUT, NODE, CLIENT, NET
    OUT = os.path.join(BUILD, name)
    NODE, CLIENT, NET = (f"mv-test-{part}-{name}" for part in ("node", "client", "net"))
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(OUT)
    open(os.path.join(OUT, "client.log"), "w").close()
    tone_file("t440.sln", 440, 8000)

    remove_containers()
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
        GROUPS[name][0](ip)
    finally:
        with open(os.path.join(OUT, "node.log"), "w") as f:
            f.write(sh("docker", "logs", NODE, check=False))
        remove_containers()
    sys.exit(1 if failures else 0)


def spawn(name):
    """Run a group in a process of its own, keeping what it prints."""
    started = time.time()
    r = subprocess.run([sys.executable, "-I", os.path.abspath(__file__), "--group", name],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    with open(os.path.join(BUILD, f"{name}.log"), "w") as f:
        f.write(r.stdout)
    return name, r.returncode, r.stdout, time.time() - started


def main():
    p = argparse.ArgumentParser(description="Node tests; with no groups named, all of them.")
    p.add_argument("groups", nargs="*", metavar="group", help=", ".join(GROUPS))
    p.add_argument("--list", action="store_true", help="say what each group covers")
    p.add_argument("--jobs", type=int, default=0, help="groups at a time (default: all)")
    p.add_argument("--group", help=argparse.SUPPRESS)  # how a group's process is started
    args = p.parse_args()
    if args.group:
        run_group(args.group)
    if args.list:
        for name, (_, covers) in GROUPS.items():
            print(f"{name:12} {covers}")
        return
    unknown = [g for g in args.groups if g not in GROUPS]
    if unknown:
        p.error(f"no such group: {', '.join(unknown)} (there are: {', '.join(GROUPS)})")
    names = list(dict.fromkeys(args.groups)) or list(GROUPS)

    started = time.time()
    build()
    ok, failed, times = 0, [], []
    with concurrent.futures.ThreadPoolExecutor(args.jobs or len(names)) as pool:
        for done in concurrent.futures.as_completed([pool.submit(spawn, n) for n in names]):
            name, code, out, seconds = done.result()
            print(f"\n==== {name} ({seconds:.0f} s)\n{out}", end="", flush=True)
            lines = out.splitlines()
            ok += sum(l.startswith("  ok ") for l in lines)
            bad = [f"{name}: {l[7:]}" for l in lines if l.startswith("  FAIL ")]
            if code and not bad:
                bad = [f"{name}: did not finish"]
            failed += bad
            times.append((seconds, name))
    print("\n" + ", ".join(f"{n} {s:.0f} s" for s, n in sorted(times, reverse=True)))
    print(f"{ok} ok, {len(failed)} failure(s) in {time.time() - started:.0f} s")
    for line in failed:
        print("  " + line)
    sys.exit(1 if failed else 0)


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

    def sent(command):
        ast(command)
        c.cmd("run 1500")
        return c.get("message")

    got = sent("rpt sendtext 1999 N0CALL hello to you")
    check("a text message to our call sign arrives",
          got == "1|1999|hello to you" and int(c.cmd("run 100").get("ms", "0")) > 0, got)
    got = sent("rpt sendtext 1999 1998 not for us")
    check("one for another node is ignored", got == "1|1999|hello to you", got)
    got = sent("rpt sendall 1999 to everyone")
    check("one for everyone arrives", got == "2|1999|to everyone", got)
    got = sent("rpt sendall 1999 to everyone")
    check("the same words again count as another", got == "3|1999|to everyone", got)

    c.cmd("disconnect")
    c.cmd("run 1500")
    check("the list is cleared on disconnect", c.get("links").endswith("|"), c.get("links"))
    check("and the message", c.get("message") == "", c.get("message"))
    kept = dict(kv.split("=") for kv in c.get("stats").split(";"))
    check("figures stay readable afterwards, and in the totals",
          int(kept["au"]) == up and int(kept["tu"]) == int(kept["wu"]),
          f"{kept['au']} {kept['tu']} {kept['wu']}")
    c.close()


def db(ratio):
    return 20 * math.log10(max(ratio, 1e-9))


def processing_tests(ip):
    print("processing, as the node receives it (SLIN16)")
    c = Client(ip)
    c.config("slin16")
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1", 30)
    check("connects", s.get("ready") == "1", s.get("msg"))
    c.cmd("run 4000")
    key = [2000]

    def over(tag, hz=700, amp=2000, noise=0):
        key[0] += 1
        c.cmd(f"noise {noise}")
        c.cmd(f"mic {hz} {amp}")
        path = os.path.join(OUT, f"{tag}.sln16")
        if os.path.exists(path):
            os.remove(path)
        chan = link_channel()
        ast(f"mixmonitor start {chan} /out/{tag}.mix.wav,r(/out/{tag}.sln16)")
        c.cmd(f"key {key[0]}")
        c.cmd("run 3200")
        c.cmd("key 0")
        c.cmd("run 900")
        ast(f"mixmonitor stop {chan}")
        c.cmd("run 300")
        c.cmd("noise 0")
        return samples(path)

    def settled(x):
        """Level (RMS) in the middle of the over, and the peak of all of it."""
        loud = loud_span(x, 16000, 30)
        mid = loud[16000: 16000 * 5 // 2]
        rms = math.sqrt(sum(v * v for v in mid) / max(len(mid), 1))
        return rms, max((abs(v) for v in x), default=0), len(loud) / 16000

    c.proc()
    plain, _, _ = settled(over("p_plain"))
    c.proc(tx=dict(gain=12))
    rms, _, _ = settled(over("p_gain"))
    check("microphone gain +12 dB", abs(db(rms / plain) - 12) < 0.3, f"{db(rms / plain):+.2f} dB")
    c.proc(tx=dict(eq=1, mf=700, mg=-12, mq=2))
    rms, _, _ = settled(over("p_eq"))
    check("equaliser cuts 12 dB at 700 Hz", abs(db(rms / plain) + 12) < 0.4,
          f"{db(rms / plain):+.2f} dB")
    c.proc(tx=dict(comp=1, th=-40, ratio=4))
    rms, _, _ = settled(over("p_comp", amp=8000))
    c.proc()
    loud, _, _ = settled(over("p_loud", amp=8000))
    check("compressor reduces a loud tone", -23 < db(rms / loud) < -18,
          f"{db(rms / loud):+.2f} dB (expected about -21)")
    c.proc(tx=dict(gain=30, eq=1, lg=15, mg=15, hg=15, comp=1, mk=24))
    x = over("p_max", amp=30000)
    peak = db(max(abs(v) for v in x) / 32768)
    check("everything turned up: still never above -5 dBFS", peak <= -4.99, f"{peak:.2f} dBFS")

    c.proc()
    rms, _, _ = settled(over("p_noise", amp=0, noise=3000))
    c.proc(tx=dict(denoise=1))
    quiet, _, _ = settled(over("p_denoise", amp=0, noise=3000))
    check("noise removal takes steady noise out", db(quiet / rms) < -25,
          f"{db(quiet / rms):+.1f} dB")
    _, _, seconds = settled(over("p_tail", hz=300, amp=12000))
    check("a whole over arrives with noise removal on", 2.8 < seconds, f"{seconds:.2f} s")

    print("incoming audio")

    def listen():
        c.cmd("run 5000")
        c.cmd("rec /out/speaker.raw")
        ast("rpt playback 1999 /out/t440")
        for _ in range(48):
            c.cmd("run 250")
        c.cmd("rec off")
        x = samples(os.path.join(OUT, "speaker.raw"))
        return max((tone_level(x[i:i + 22050], 440, 44100)
                    for i in range(0, len(x) - 22050 + 1, 11025)), default=0.0)

    c.proc()
    plain = listen()
    c.proc(rx=dict(gain=-12))
    level = listen()
    check("incoming gain -12 dB", abs(db(level / plain) + 12) < 0.4, f"{db(level / plain):+.2f} dB")
    c.proc(rx=dict(agc=1, agct=-30))
    level = listen()
    heard = db(level / math.sqrt(2) / 32768)
    check("automatic gain brings it to the target", -33 < heard < -27,
          f"{heard:.1f} dBFS RMS for a target of -30")
    c.proc(rx=dict(gain=20, lim=1, ceil=-10))
    level = listen()
    check("incoming limiter holds its ceiling", db(level / 32768) < -9.5,
          f"{db(level / 32768):.1f} dBFS")
    c.proc()
    c.volume = -20
    c.config("slin16")
    level = listen()
    check("volume -20 dB", abs(db(level / plain) + 20) < 0.4, f"{db(level / plain):+.2f} dB")
    c.volume = 0
    c.config("slin16")

    print("sidetone and quiet while talking")

    def while_keyed(hz=700):
        key[0] += 1
        c.cmd("run 6000")
        c.cmd("mic 700 0")
        c.cmd(f"key {key[0]}")
        c.cmd("run 1500")
        c.cmd("rec /out/speaker.raw")
        c.cmd(f"mic {hz} 12000")
        c.cmd("run 1000")
        c.cmd("rec off")
        c.cmd("key 0")
        c.cmd("run 600")
        return samples(os.path.join(OUT, "speaker.raw"))

    c.proc(side=1)
    c.cmd("speaker 0")
    c.cmd("run 1500")
    x = while_keyed()
    onset = next((i for i, v in enumerate(x) if abs(v) > 1000), None)
    level = tone_level(x[22050:], 700, 44100)
    check("sidetone: own voice in the headphones", 3500 < level < 8000, f"{level:.0f}")
    check("sidetone delay is small", onset is not None and onset < 44100 * 60 // 1000,
          f"{onset * 1000 / 44100 if onset is not None else -1:.0f} ms")
    c.proc(tx=dict(denoise=1), side=1)
    x = while_keyed()
    onset = next((i for i, v in enumerate(x) if abs(v) > 300), None)
    print(f"  note sidetone delay with noise removal on: "
          f"{onset * 1000 / 44100 if onset is not None else -1:.0f} ms")
    c.proc(side=1)
    c.cmd("speaker 1")
    x = while_keyed()
    check("no sidetone on the speaker", max((abs(v) for v in x), default=0) < 30,
          f"peak {max(abs(v) for v in x)}")
    c.proc()
    c.cmd("speaker 0")
    c.cmd("run 1500")
    x = while_keyed()
    check("no sidetone when off", max(abs(v) for v in x) < 30, f"peak {max(abs(v) for v in x)}")

    # Someone else talks through the node while we do: does it reach us, and is
    # it silenced when we are on the speaker?
    other = Client(ip, name=CLIENT + "-other", call="N0TALK")
    other.config("ulaw")
    other.cmd("connect 1999")
    s = other.until(lambda s: s.get("ready") == "1", 30)
    check("a second app user connects", s.get("ready") == "1", s.get("msg"))

    def both(a, b):
        """Commands to the two clients, running at the same time."""
        for peer, line in ((c, a), (other, b)):
            peer.p.stdin.write(line + "\n")
            peer.p.stdin.flush()
        c.p.stdout.readline()
        other.p.stdout.readline()

    def doubled():
        """What we hear while we and the other user are both transmitting."""
        key[0] += 1
        c.cmd("mic 700 0")
        both("run 7000", "run 7000")
        other.cmd("mic 440 12000")
        other.cmd(f"key {key[0]}")
        c.cmd(f"key {key[0]}")
        both("run 2000", "run 2000")
        c.cmd("rec /out/speaker.raw")
        both("run 1500", "run 1500")
        c.cmd("rec off")
        c.cmd("key 0")
        other.cmd("key 0")
        both("run 600", "run 600")
        return samples(os.path.join(OUT, "speaker.raw"))

    c.proc()
    c.cmd("speaker 0")
    x = doubled()
    heard = tone_level(x[11025:55125], 440, 44100) if len(x) > 55125 else 0
    print(f"  note app_rpt sends us another user's audio while we transmit: "
          f"{'yes' if heard > 1000 else 'no'} ({heard:.0f})")
    if heard > 1000:
        c.cmd("speaker 1")
        peak = max(abs(v) for v in doubled())
        check("speaker: the node is silent while talking", peak < 30, f"peak {peak}")
        c.proc(duck=0)
        x = doubled()
        still = tone_level(x[11025:55125], 440, 44100)
        check("unless that is switched off", still > 1000, f"{still:.0f}")
    other.cmd("disconnect")
    other.cmd("run 1000")
    other.close()
    c.cmd("speaker 1")

    c.proc(tx=dict(denoise=1, eq=1, comp=1), rx=dict(denoise=1, agc=1, eq=1, comp=1, lim=1))
    ast("rpt playback 1999 /out/t440")
    c.cmd("key 9000")
    c.cmd("run 4000")
    stats = dict(kv.split("=") for kv in c.get("stats").split(";"))
    c.cmd("key 0")
    c.cmd("run 1000")
    print(f"  note everything on, in this container: load {int(stats['load']) / 10}% of one "
          f"core, longest pass {int(stats['peak']) / 1000} ms")
    check("reports its processing load", 0 < int(stats["load"]) < 500, stats["load"])
    c.cmd("disconnect")
    c.cmd("run 1000")
    log = open(os.path.join(OUT, "client.log")).read()
    line = [l for l in log.splitlines() if "engine load:" in l][-1].split("movestar: ")[-1]
    check("logs the load of the call", "average" in line and "busiest" in line, line)
    c.close()


def wav(path, rate=8000):
    """The samples of a recording, after checking its header."""
    with open(path, "rb") as f:
        head, data = f.read(44), f.read()
    found = int.from_bytes(head[24:28], "little")
    good = (head[:4] == b"RIFF" and head[8:16] == b"WAVEfmt " and found == rate and
            head[22] == 1 and head[34] == 16 and
            int.from_bytes(head[40:44], "little") == len(data))
    check(f"{os.path.basename(path)}: a mono WAV at {rate} Hz with a true header", good,
          f"{found} Hz, {len(data)} bytes")
    a = array.array("h")
    a.frombytes(data[: len(data) // 2 * 2])
    return a


def strongest(x, hz, rate=8000):
    """The best half second of a tone: its level, and where it is."""
    half = rate // 2
    return max(((tone_level(x[i:i + half], hz, rate), i)
                for i in range(0, len(x) - half + 1, half // 2)), default=(0.0, 0))


def fresh_module():
    """A module folder with a one-node directory; returns where recordings go."""
    module = os.path.join(OUT, "module")
    shutil.rmtree(module, ignore_errors=True)
    os.makedirs(os.path.join(module, "state"))
    os.makedirs(os.path.join(module, "recordings"))
    with open(os.path.join(module, "state", "nodedb.txt"), "w") as f:
        f.write("1999|N0NODE|Test node|Here\n")
    return os.path.join(module, "recordings")


def recording_tests(ip):
    print("recording, replay and saving recent audio")
    folder = fresh_module()
    c = Client(ip, module="/out/module")
    c.config("ulaw")
    c.proc()
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1", 30)
    check("connects", s.get("ready") == "1", s.get("msg"))
    c.cmd("run 6000")
    key = [3000]
    ran = [0]

    def run(ms):
        ran[0] += ms
        return c.cmd(f"run {ms}")

    def settings(mode, log=0, full=0):
        Client.revision += 1
        s = c.cmd(f"rec_config {Client.revision}|{mode},500,1,1,15,{full},{log}")
        return s.get("rcv") == str(Client.revision)

    def heard_and_said():
        """The node plays a tone, then we transmit one."""
        ast("rpt playback 1999 /out/t440")
        for _ in range(28):
            run(250)
        key[0] += 1
        c.cmd("mic 700 32000")
        c.cmd(f"key {key[0]}")
        run(2500)
        c.cmd("key 0")
        c.cmd("mic 700 0")
        for _ in range(16):
            run(250)

    def new_files(before):
        return sorted(set(os.listdir(folder)) - before) if os.path.isdir(folder) else []

    def listing():
        return set(os.listdir(folder)) if os.path.isdir(folder) else set()

    check("takes the recording settings", settings(0, log=1))
    before = listing()
    started = time.time()
    c.cmd("record 1")
    s = run(200)
    check("recording", s.get("rec") == "1" and s.get("rr") == "1", s.get("rec"))
    heard_and_said()
    c.cmd("record 0")
    s = run(200)
    wall = time.time() - started
    check("stopped, one file", s.get("rec") == "0" and s.get("rr") == "2" and s.get("rn") == "1",
          f"{s.get('rec')} {s.get('rr')} {s.get('rn')}")
    files = new_files(before)
    names = [f for f in files if f.endswith(".wav")]
    check("named for the time, node and call sign",
          len(names) == 1 and names[0].endswith("Z_1999_N0NODE.wav"), str(files))
    if names:
        x = wav(os.path.join(folder, names[0]))
        seconds = len(x) / 8000
        check("continuous: as long as it ran", abs(seconds - wall) < 1.5,
              f"{seconds:.1f} s of {wall:.1f} s")
        rx, rx_at = strongest(x, 440)
        tx, tx_at = strongest(x, 700)
        check("the node is in it", rx > 2000, f"{rx:.0f}")
        check("and what we transmitted, after it", tx > 8000 and tx_at > rx_at,
              f"{tx:.0f} at {tx_at / 8000:.1f} s")
        peak = db(max(abs(v) for v in x[tx_at:tx_at + 4000]) / 32768)
        check("as limited for transmission", peak < -4.5, f"{peak:.2f} dBFS")
        log = open(os.path.join(folder, names[0][:-4] + ".txt")).read()
        check("the time log has both sides",
              "received from 1999" in log and "transmitted to 1999" in log,
              log.replace("\n", " / ").replace("\t", " "))

    check("one file per transmission", settings(2))
    before = listing()
    c.cmd("record 1")
    heard_and_said()
    c.cmd("record 0")
    s = run(200)
    files = new_files(before)
    check("separate files", len(files) >= 2 and s.get("rn") == str(len(files)),
          f"{len(files)} files, DSP says {s.get('rn')}")
    parts = [wav(os.path.join(folder, f)) for f in files]
    got_rx = [i for i, p in enumerate(parts) if strongest(p, 440)[0] > 2000]
    got_tx = [i for i, p in enumerate(parts) if strongest(p, 700)[0] > 8000]
    check("the node's and ours apart", got_rx and got_tx and not set(got_rx) & set(got_tx),
          f"node in {got_rx}, ours in {got_tx} of {[round(len(p) / 8000, 1) for p in parts]} s")

    check("compressed time", settings(1))
    before = listing()
    started = time.time()
    c.cmd("record 1")
    heard_and_said()
    for _ in range(24):
        run(250)
    heard_and_said()
    c.cmd("record 0")
    run(200)
    wall = time.time() - started
    files = new_files(before)
    check("one file", len(files) == 1, str(files))
    if files:
        x = wav(os.path.join(folder, files[0]))
        check("long gaps are cut", 8 < len(x) / 8000 < wall - 8,
              f"{len(x) / 8000:.1f} s of {wall:.1f} s")
        check("both sides are in it", strongest(x, 440)[0] > 2000 and strongest(x, 700)[0] > 8000)

    before = listing()
    s = c.cmd("capture 1")
    s = run(300)
    files = new_files(before)
    check("saves recent audio", s.get("rr") == "3" and len(files) == 1 and
          files[0].endswith("_1999_N0NODE_recent.wav"), f"{s.get('rr')} {files}")
    if files:
        x = wav(os.path.join(folder, files[0]))
        check("the last minute", 55 < len(x) / 8000 <= 60.1 and s.get("rd") == "60",
              f"{len(x) / 8000:.1f} s, DSP says {s.get('rd')}")
        check("with both sides", strongest(x, 440)[0] > 2000 and strongest(x, 700)[0] > 8000)

    print("replay")
    c.cmd("run 4000")
    ast("rpt playback 1999 /out/t440")
    for _ in range(40):
        s = c.cmd("run 250")
    check("a transmission to replay", int(s.get("lo", "0")) >= 2, s.get("lo"))
    c.cmd("mute 1")
    c.cmd("rec /out/speaker.raw")
    s = c.cmd("replay 1")
    s = c.cmd("run 200")
    check("replaying", s.get("lp") == "1", s.get("lp"))
    s = c.until(lambda s: s.get("lp") == "0", 20)
    c.cmd("rec off")
    check("ends by itself", s.get("lp") == "0", s.get("lp"))
    x = samples(os.path.join(OUT, "speaker.raw"))
    onset = next((i for i, v in enumerate(x) if abs(v) > 1000), 0)
    level, _ = strongest(x, 440, 44100)  # what the speaker got
    check("heard again, even when muted, after a pause for the announcement",
          level > 2000 and 0.9 < onset / 44100 < 2.0, f"{level:.0f}, from {onset / 44100:.2f} s")
    c.cmd("mute 0")
    c.cmd("replay 1")
    c.cmd("run 1500")
    key[0] += 1
    c.cmd(f"key {key[0]}")
    s = c.cmd("run 400")
    check("keying stops a replay", s.get("lp") == "0", s.get("lp"))
    c.cmd("key 0")
    c.cmd("run 600")

    print("replay on the air")
    c.proc(tx=dict(gain=-30))  # microphone processing must leave the replay alone
    c.cmd("mic 700 32000")  # and the mic must not get out with it

    def on_air(tag, during):
        """What the node receives while `during` runs."""
        path = os.path.join(OUT, f"{tag}.sln")
        if os.path.exists(path):
            os.remove(path)
        chan = link_channel()
        ast(f"mixmonitor start {chan} /out/{tag}.mix.wav,r(/out/{tag}.sln)")
        during()
        c.cmd("run 900")
        ast(f"mixmonitor stop {chan}")
        c.cmd("run 300")
        return samples(path) if os.path.exists(path) else array.array("h")

    def sending():
        s = c.cmd("replay 2")
        return c.until(lambda s: s.get("tx") == "3", 4)

    def whole():
        c.cmd("rec /out/speaker.raw")
        s = c.cmd("replay 2")
        s = c.cmd("run 500")
        check("on the air, waits for the announcement before keying",
              s.get("tx") == "0" and s.get("lp") == "1", f"tx {s.get('tx')} lp {s.get('lp')}")
        s = c.until(lambda s: s.get("tx") == "3", 4)
        check("then transmits", s.get("tx") == "3", s.get("tx"))
        s = c.until(lambda s: s.get("lp") == "0" and s.get("tx") == "0", 20)
        check("and stops by itself", s.get("lp") == "0" and s.get("tx") == "0",
              f"tx {s.get('tx')} lp {s.get('lp')}")
        c.cmd("rec off")

    x = on_air("air", whole)
    sent, _ = strongest(x, 440)
    mic, _ = strongest(x, 700)
    here, _ = strongest(samples(os.path.join(OUT, "speaker.raw")), 440, 44100)
    check("the node hears the replay, without the mic's gain",
          sent > 2000 and abs(20 * math.log10(sent / max(here, 1))) < 6,
          f"node {sent:.0f}, speaker {here:.0f}")
    check("and nothing of the mic", mic < sent / 50, f"{mic:.0f}")
    peak = max((abs(v) for v in x), default=0)
    check("limited like the mic", peak <= 32768 * 10 ** (-4.99 / 20), f"{peak}")
    check("heard here as it is sent", here > 2000, f"{here:.0f}")

    c.proc()

    def cut_in():
        sending()
        c.cmd("run 700")
        key[0] += 1
        c.cmd(f"key {key[0]}")
        s = c.cmd("run 1500")
        check("talking cuts in on a replay", s.get("lp") == "0" and s.get("tx") == "3",
              f"tx {s.get('tx')} lp {s.get('lp')}")
        c.cmd("key 0")

    x = on_air("cutin", cut_in)
    check("and the mic is what goes out then", strongest(x, 700)[0] > 2000,
          f"{strongest(x, 700)[0]:.0f}")
    c.cmd("run 600")
    sending()
    c.cmd("run 500")
    c.cmd("replay 0")
    s = c.cmd("run 400")
    check("stopping a replay unkeys", s.get("lp") == "0" and s.get("tx") == "0",
          f"tx {s.get('tx')} lp {s.get('lp')}")
    c.cmd("run 600")
    sending()
    c.cmd("parked 1")
    s = c.cmd("run 400")
    check("going to the background ends it, and it does not carry on",
          s.get("tx") == "0" and s.get("lp") == "0" and s.get("why") == "2",
          f"tx {s.get('tx')} lp {s.get('lp')} why {s.get('why')}")
    c.cmd("parked 0")
    c.cmd("mic 700 0")
    c.cmd("run 600")

    c.cmd("replay 1")
    c.cmd("run 500")
    c.cmd("parked 1")
    s = c.cmd("run 400")
    check("so does leaving for the background", s.get("lp") == "0", s.get("lp"))

    check("or at 44.1 kHz", settings(0, full=1))
    before = listing()
    c.cmd("record 1")
    ast("rpt playback 1999 /out/t440")
    c.cmd("run 6000")
    check("records in the background", c.cmd("run 100").get("rec") == "1")
    c.close()  # quitting while recording
    files = new_files(before)
    check("quitting finishes the file", len(files) >= 1, str(files))
    if files:
        x = wav(os.path.join(folder, files[0]), 44100)
        check("with the audio in it", strongest(x, 440, 44100)[0] > 2000,
              f"{len(x) / 44100:.1f} s")


def wideband_recording(ip):
    """A 16 kHz codec gives 16 kHz files, with both directions in them."""
    folder = fresh_module()
    before = set()
    c = Client(ip, module="/out/module")
    c.config("slin16")
    c.proc()
    c.cmd("connect 1999")
    s = c.until(lambda s: s.get("ready") == "1", 30)
    check("connects in SLIN16", s.get("ready") == "1", s.get("msg"))
    c.cmd("run 5000")
    c.cmd("record 1")
    c.cmd("mic 6000 20000")
    c.cmd("key 4000")
    c.cmd("run 2500")
    c.cmd("key 0")
    c.cmd("run 500")
    c.cmd("record 0")
    c.cmd("run 300")
    c.close()
    files = sorted(set(os.listdir(folder)) - before)
    check("one file", len(files) == 1, str(files))
    if files:
        x = wav(os.path.join(folder, files[0]), 16000)
        level, _ = strongest(x, 6000, 16000)
        check("with what 8 kHz could not hold", level > 5000, f"6000 Hz at {level:.0f}")


def reconnect_recording(ip):
    """A recording left on has a file for each connection, ending with it."""
    folder = fresh_module()
    before = set()
    c = Client(ip, module="/out/module")
    c.config("ulaw")
    c.proc()
    c.cmd("record 1")
    c.cmd("run 1000")
    check("nothing is written before connecting", set(os.listdir(folder)) == before)
    sizes = {}
    for turn in ("first", "second"):
        c.cmd("connect 1999")
        s = c.until(lambda s: s.get("ready") == "1", 30)
        check(f"{turn} connection", s.get("ready") == "1", s.get("msg"))
        c.cmd("run 3000")
        c.cmd("disconnect")
        c.cmd("run 500")
        new = sorted(set(os.listdir(folder)) - before - set(sizes))
        check("the disconnect finishes its file", len(new) == 1, str(new))
        for name in new:
            sizes[name] = os.path.getsize(os.path.join(folder, name))
            # from the answer, which is some seconds before we may transmit
            seconds = len(wav(os.path.join(folder, name))) / 8000
            check(f"{name}: the node in the name, as long as the call",
                  "_1999_N0NODE" in name and 3.4 < seconds < 5.8, f"{seconds:.1f} s")
        s = c.cmd("run 2000")
        check("still recording", s.get("rec") == "1")
    s = c.cmd("record 0")
    s = c.cmd("run 300")
    c.close()
    files = set(os.listdir(folder)) - before
    check("two files, with nothing added since", files == set(sizes) and s.get("rn") == "2" and
          all(os.path.getsize(os.path.join(folder, n)) == v for n, v in sizes.items()),
          f"{sorted(files)}, DSP says {s.get('rn')}")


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
    c.cmd("run 600")
    c.config("ulaw", limit=10)
    c.cmd("key 4")
    s = c.cmd("run 9000")
    check("transmitting up to the time limit", s.get("tx") == "3", s.get("tx"))
    s = c.cmd("run 2000")
    check("the time limit releases the key", s.get("tx") == "0" and s.get("why") == "4",
          f"tx {s.get('tx')} why {s.get('why')}")
    check("node unkeyed at the limit", links().endswith("U"), links())
    c.cmd("key 0")
    c.config("ulaw")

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
        check("detects the lost connection",
              s.get("msg") == "Connection lost" and s.get("failed") == "1",
              f"{s.get('msg')} after {time.time() - t0:.0f} s")
        check("and stops transmitting", s.get("tx") == "0", s.get("tx"))
    finally:
        sh("docker", "unpause", NODE)
    c.close()


GROUPS = {
    "call": (run_tests, "login, connect, transmit, receive, keying limits, disconnect"),
    "links": (link_tests, "linked nodes, talker query, DTMF, statistics, mute"),
    "processing": (processing_tests, "both processing chains, sidetone, ducking, load"),
    "recording": (recording_tests, "recording modes, time log, save recent, replay"),
    "wideband": (wideband_recording, "a 16 kHz recording"),
    "reconnect": (reconnect_recording, "a recording across two connections"),
    "codecs": (codec_tests, "each codec, priority and fallback"),
}


if __name__ == "__main__":
    main()
