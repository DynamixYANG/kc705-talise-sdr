import sys, time, threading, subprocess, json
sys.path.insert(0, "tools/kc705ctl")
from kc705ctl.device import Device
from kc705ctl.transport import unpack_header, TransportError, FLAG_SOB, PKT_HDR
CLI = ["python3", "-m", "kc705ctl", "--pcie", "/dev/xdma0"]
CWD = "tools/kc705ctl"
dev = Device.open(pcie="/dev/xdma0")
def cli(*a):
    t = time.monotonic()
    p = subprocess.run(CLI + list(a), cwd=CWD, capture_output=True, text=True)
    return time.monotonic() - t, p.returncode, (p.stdout + p.stderr).strip()
def snap(tag):
    s = {"tag": tag}
    s["radio"] = cli("status")[2].splitlines()[:6]
    s["tx_atten"] = [cli("tx-atten", str(c))[2] for c in (0, 1)]
    s["orx_input"] = cli("orx-input")[2]
    s["orx_gain"] = [cli("orx-gain", str(c))[2] for c in (0, 1)]
    cs = cli("cal", "status")[2] if True else ""
    s["cal"] = cs[:900]
    s["ORX.INPUT"] = dev.read("ORX.INPUT")
    print(json.dumps(s, indent=1), flush=True)
def cal_iter():
    return cli("--json", "cal", "status")[2]
pkts = []; stop = False
def reader():
    dev.write("ORX.CTRL", 2); time.sleep(0.05)
    link = dev.t.open_rx(65536)
    dev.write("ORX.CTRL", 1)
    while not stop:
        p = link.recv(0.1)
        now = time.monotonic()
        if p is None: continue
        try: h = unpack_header(p)
        except TransportError: continue
        pkts.append((now, h["seq"], h["epoch"], h["orx_input"], h["flags"], h["lost"], h["source"], h["stride"], len(p)))
    link.close()
print("== baseline"); snap("baseline")
print("cal json before:", cal_iter()[:700], flush=True)
print("== idle switch to ORx2"); r = cli("orx-input", "2", "--yes"); print("time %.2f s rc %d: %s" % r, flush=True)
snap("after idle switch to ORx2")
time.sleep(3)
print("cal json 3 s later (ORx2):", cal_iter()[:700], flush=True)
print("== stream on ORx2 (/8), then switch to ORx1 during the stream")
dev.claim() if hasattr(dev, "claim") else None
dev.write("ORX.DECIM", 3)
th = threading.Thread(target=reader); th.start(); time.sleep(1.5)
n0 = len(pkts); print("packets before switch", n0, "orx_input", {p[3] for p in pkts}, "epoch", {p[2] for p in pkts}, flush=True)
tsw = time.monotonic(); r = cli("orx-input", "1", "--yes"); tdone = time.monotonic()
print("switch during stream: time %.2f s rc %d: %s" % r, flush=True)
time.sleep(1.5); stop = True; th.join()
dev.write("ORX.CTRL", 2); dev.write("ORX.DECIM", 0)
pre = [p for p in pkts if p[0] < tsw]; post = [p for p in pkts if p[0] > tdone - 0.2]
print("pre-switch packets %d orx_input %s epochs %s" % (len(pre), {p[3] for p in pre}, {p[2] for p in pre}))
print("post-switch packets %d orx_input %s epochs %s first flags 0x%x" % (len(post), {p[3] for p in post}, {p[2] for p in post}, post[0][4] if post else -1))
if pre and post: print("stream gap (last pre packet to first post packet): %.2f s" % (post[0][0] - pre[-1][0]))
print("seq gaps within post:", sum(1 for a, b in zip(post, post[1:]) if b[1] != a[1] + 1 and b[2] == a[2]), "lost sum", sum(p[5] for p in pkts))
snap("after switch back to ORx1")
print("cal json after (ORx1):", cal_iter()[:700], flush=True)
