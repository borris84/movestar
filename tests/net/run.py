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
    dsp = ["plugin", "engine", "ptt", "iax2", "md5", "ulaw", "jitter", "limiter",
           "resample", "resolve"]
    sh("docker", "run", "--rm", "-v", f"{ROOT}:/build", "-w", "/build", "movestar-builder",
       "gcc", "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra", "-Werror", "-Isrc/dsp",
       "tests/net/client.c", "tests/host/fake_dialer.c",
       *[f"src/dsp/{f}.c" for f in dsp], "-o", "build/net/client", "-lpthread", "-lm", "-lresolv")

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
    finally:
        with open(os.path.join(OUT, "node.log"), "w") as f:
            f.write(sh("docker", "logs", NODE, check=False))
        sh("docker", "rm", "-f", NODE, CLIENT, check=False)
        sh("docker", "network", "rm", NET, check=False)
    print(f"\n{len(failures)} failure(s)" + (": " + ", ".join(failures) if failures else ""))
    sys.exit(1 if failures else 0)


def run_tests(ip):
    print("login and connect")
    c = Client(ip)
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
