import os, sys, time, struct, select
sys.path.insert(0, "tools/kc705ctl")
from kc705ctl.device import Device
dev = Device.open(pcie="/dev/xdma0"); dev.claim() if hasattr(dev, "claim") else None
M = 0xC7050002
def scan(b):
    n = len(b) // 4; w = struct.unpack("<%dI" % n, b[:n * 4]); out = []
    for i in range(0, n - 7, 4):
        if w[i] == M and w[i+3] % 16 == 0 and w[i+3] <= 65504 and (w[i+1] & 0xF) == 0:
            out.append((i * 4, w[i+1], w[i+2], w[i+3], w[i+4], w[i+6] >> 16, w[i+7]))
    return out
dev.write("ORX.DECIM", 3)
for rd, label in [(65536, "64 KiB reads"), (1 << 20, "1 MiB reads"), (1 << 20, "1 MiB reads"), (262144, "256 KiB reads")]:
    dev.write("ORX.CTRL", 2); time.sleep(0.1)
    fd = os.open("/dev/xdma0_c2h_0", os.O_RDONLY)
    dev.write("ORX.CTRL", 1)
    print("== %s" % label)
    off = 0; reads = []
    for k in range(4):
        r, _, _ = select.select([fd], [], [], 1.0)
        if not r: break
        b = os.read(fd, rd); reads.append(len(b))
        hs = scan(b)
        print(" read %d: %d bytes, headers (offset,w1,seq,len,ts_lo,epoch,lost):" % (k, len(b)), [(h[0], hex(h[1]), h[2], h[3], hex(h[4]), h[5], h[6]) for h in hs][:5], flush=True)
        if k == 0: print("  first 8 words:", [hex(x) for x in struct.unpack("<8I", b[:32])])
    dev.write("ORX.CTRL", 2); os.close(fd)
dev.write("ORX.DECIM", 0); dev.write("ORX.CTRL", 2)
