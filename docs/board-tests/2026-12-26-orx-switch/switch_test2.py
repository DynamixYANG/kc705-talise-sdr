import sys, time, threading, subprocess, json, os
sys.path.insert(0, "tools/kc705ctl")
from kc705ctl.device import Device
from kc705ctl.transport import unpack_header, TransportError
CLI = ["python3", "-m", "kc705ctl", "--pcie", "/dev/xdma0"]; CWD = "tools/kc705ctl"
dev = Device.open(pcie="/dev/xdma0")
def cli(*a):
    t = time.monotonic(); p = subprocess.run(CLI + list(a), cwd=CWD, capture_output=True, text=True)
    return time.monotonic() - t, p.returncode, (p.stdout + p.stderr).strip()
def trk():
    d = json.loads(cli("--json", "cal", "status")[2])["tracking"]
    return {k: (v["iterations"], v["updates"], v["percent"], hex(v["self_check_irr_db"]) if "self_check_irr_db" in v else None) for k, v in d.items()}
def tdelta(tag, secs=5):
    a = trk(); time.sleep(secs); b = trk()
    print(tag, "tracking iterations delta over %d s:" % secs, {k: b[k][0] - a[k][0] for k in a}, "| state", b, flush=True)
pkts = []; stop = False; errs = []
def reader():
    dev.write("ORX.CTRL", 2); time.sleep(0.05)
    link = dev.t.open_rx(65536); dev.write("ORX.CTRL", 1)
    while not stop:
        try: p = link.recv(0.1)
        except OSError as e:
            errs.append((time.monotonic(), str(e))); time.sleep(0.05); continue
        if p is None: continue
        try: h = unpack_header(p)
        except TransportError: continue
        pkts.append((time.monotonic(), h["seq"], h["epoch"], h["orx_input"], h["flags"], h["lost"]))
    link.close()
print("ORx enable state:", cli("--json", "cal", "status")[2][:0], dev.read("ORX.CTRL"), flush=True)
tdelta("ORx1 idle")
print("switch to ORx2: %.1f s rc %d %s" % cli("orx-input", "2", "--yes"), flush=True)
tdelta("ORx2 idle")
dev.write("ORX.DECIM", 3)
th = threading.Thread(target=reader); th.start(); time.sleep(1.5)
print("before: packets", len(pkts), "orx_input", {p[3] for p in pkts}, flush=True)
tsw = time.monotonic(); r = cli("orx-input", "1", "--yes"); tdone = time.monotonic()
print("switch during stream: %.1f s rc %d %s" % r, flush=True)
time.sleep(2); stop = True; th.join()
dev.write("ORX.CTRL", 2); dev.write("ORX.DECIM", 0)
pre = [p for p in pkts if p[0] < tsw]; post = [p for p in pkts if p[0] >= tdone - 1]
print("read errors during switch:", len(errs), errs[:1], errs[-1:])
print("pre: %d pkts orx_input %s epochs %s" % (len(pre), {p[3] for p in pre}, {p[2] for p in pre}))
print("post: %d pkts orx_input %s epochs %s first flags 0x%x first seq %d" % (len(post), {p[3] for p in post}, {p[2] for p in post}, post[0][4] if post else -1, post[0][1] if post else -1))
if pre and post: print("stream outage %.1f s; lost sum %d" % (post[0][0] - pre[-1][0], sum(p[5] for p in pkts)))
tdelta("ORx1 idle again")
print("final", dev.read("ORX.INPUT"), hex(dev.read("ORX.CTRL")), dev.read("ORX.DECIM"))
