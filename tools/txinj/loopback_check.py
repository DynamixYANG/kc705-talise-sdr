#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Play a DDR3 waveform on the board and capture what reaches the DAC through the digital loopback
(ORX.SRC = 2), then compare with the file. PCIe only; stop other users of /dev/xdma0 first.

    python3 loopback_check.py FILE.cf32 [...]         load each file over PCIe, play, capture, compare
    python3 loopback_check.py --loaded FILE.cf32      compare what is already in DDR3 (loaded by the GUI)

Two-channel files (sidecar "channels": 2) are compared before TX.INTERP (ORX.SRC = 4), see below.

The DAC sees the file after TX.INTERP (set here from the sidecar rate). The reference is the ideal periodic
interpolation of the int16 file, so the residual is the error of the whole load / play / interpolate path.
Play and capture are armed together (same trigger); the second period is compared (filters settled)."""
import argparse
import json
import mmap
import os
import struct
import sys
import time

import numpy as np
from scipy import signal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "kc705ctl"))
from kc705ctl.device import Device  # noqa: E402
from kc705ctl.device import reg_addr as dev_reg  # noqa: E402

FS_DAC = 491.52e6
PKT = 32768
MAGIC = 0xC7050002
CFG = {"CTRL": 0xC004, "CMD": 0xC008, "STATUS": 0xC00C, "RATE_Q": 0xC010, "BUCKET_BYTES": 0xC014,
       "RB_OFFSET": 0xC018, "RB_LEN": 0xC01C, "PKT_BYTES": 0xC020}  # RTL M2b CFG channel


def wait(fn, timeout, what):
    end = time.monotonic() + timeout
    while not fn():
        if time.monotonic() > end:
            raise AssertionError("timeout: " + what)
        time.sleep(0.001)


def cfg_readback(dev, c2h, length):
    """read BURST.ORX region [0, length) through the CFG channel (c2h_1), one packet per read"""
    def w(name, v):
        dev.t.write32(CFG[name[4:]], v) if name.startswith("CFG.") else dev.write(name, v)
    w("XPORT.SEL", 1)
    w("CFG.CMD", 2)
    wait(lambda: not dev.t.read32(CFG["STATUS"]) & 1, 1, "CFG idle")
    w("CFG.CMD", 8)
    w("CFG.CTRL", (1 << 4) | (1 << 2))
    w("CFG.RATE_Q", 4 << 24)
    w("CFG.BUCKET_BYTES", 65536)
    w("CFG.PKT_BYTES", PKT)
    w("CFG.RB_OFFSET", 0)
    w("CFG.RB_LEN", 0)
    w("CFG.CMD", 1)
    out = bytearray()
    seq = 0
    while len(out) < length:
        buf = os.read(c2h, 32 + PKT)
        while len(buf) < 32 + PKT:
            buf += os.read(c2h, 32 + PKT - len(buf))
        h = struct.unpack_from("<8I", buf)
        assert h[0] == MAGIC and h[1] & 0xF == 4 and h[2] == seq and h[7] == len(out), "bad readback packet %r" % (h,)
        out += buf[32:32 + h[3]]
        seq += 1
    return bytes(out)


def to_iq16(x):
    v = x.view(np.float32) * np.float32(32768)          # same rounding as libkc705 (half away from zero)
    return np.clip(np.trunc(v + np.copysign(np.float32(0.5), v)), -32768, 32767).astype(np.int16)


def arm(dev, repeat, cap, mask):
    """play, plus capture of `cap` sample times of the channels in `mask` when cap > 0, started now"""
    if cap:
        dev.write("ORX.CHAN_MASK", mask)               # the FPGA keeps one bit; ORX.SRC = 4 follows TX.CHAN_MASK
        dev.write("ORX.FORMAT", 0)
        dev.write("BURST.ORX_BASE", dev.read("BURST.DDR_SIZE") // 2)
        dev.write("BURST.ORX_LEN", cap * 4 * bin(mask).count("1"))
    dev.write("BURST.TX_REPEAT", repeat)
    dev.t.write64(dev_reg("BURST.TRIG_TIME_LO"), 0)
    dev.write("BURST.MODE", 0b111 if cap else 0b101)    # IMMEDIATE | CAPTURE | PLAY
    dev.write("BURST.CTRL", 1)


def check(dev, c2h, path, load, sustain):
    meta = json.load(open(os.path.splitext(path)[0] + ".json"))
    fs = meta["sample_rate"]
    log2 = int(round(np.log2(FS_DAC / fs)))
    assert abs(FS_DAC / 2 ** log2 - fs) < 1 and 0 <= log2 <= 3, "rate %g is not 491.52 MSPS / 1,2,4,8" % fs
    L = 1 << log2
    chans = meta.get("channels", 1)
    mask = (1 << chans) - 1
    x = np.fromfile(path, np.complex64)
    n = len(x) // chans                                # samples per channel
    iq = to_iq16(x)
    res = dict(file=os.path.basename(path), msps=fs / 1e6, interp=L, chans=chans, samples=n)

    dev.write("BURST.CTRL", 2)
    wait(lambda: not dev.read("BURST.STATUS") & 0x13, 2, "engine idle")
    dev.write("ORX.CTRL", 0)
    dev.write("TX.INTERP", log2)
    if load:
        t = time.monotonic()
        dev.burst_load(iq.tobytes(), mask)
        res["load_s"] = round(time.monotonic() - t, 3)
        dev.write("BURST.TX_BASE", 0)
        dev.write("BURST.TX_LEN", 4 * n * chans)
    else:
        assert dev.read("TX.CHAN_MASK") == mask, "TX.CHAN_MASK %d, file needs %d" % (dev.read("TX.CHAN_MASK"), mask)
        assert dev.read("BURST.TX_LEN") == 4 * n * chans, "TX_LEN %d, file needs %d" % (dev.read("BURST.TX_LEN"), 4 * n * chans)

    # One channel: ORX.SRC = 2, the DAC words after TX.INTERP. There is only one ORx stream, so two channels
    # use ORX.SRC = 4: the played words before TX.INTERP, interleaved as TX.CHAN_MASK packs them.
    src4 = chans == 2
    dev.write("ORX.SRC", 4 if src4 else 2)
    dev.write("ORX.DECIM", log2 if src4 else 0)
    Lc = 1 if src4 else L                             # capture samples per file sample
    cap = -(-2 * n * Lc * 4 * chans // PKT) * PKT // (4 * chans)  # two periods, whole readback packets
    e0 = dev.read("BURST.ERR_COUNT")                  # read to clear
    arm(dev, 3, cap, mask)
    wait(lambda: dev.read("BURST.STATUS") & 4, 5, "play + capture done, status 0x%x" % dev.read("BURST.STATUS"))
    res["status"] = "0x%x" % dev.read("BURST.STATUS")
    res["engine_errors"] = dev.read("BURST.ERR_COUNT")
    raw = np.frombuffer(cfg_readback(dev, c2h, 4 * cap * chans), np.int16).reshape(-1, 2 * chans)
    N = n * Lc
    res.update(delay_samples=[], gain_db=[], residual_db=[])
    for ch in range(chans):
        y = raw[:, 2 * ch].astype(float) + 1j * raw[:, 2 * ch + 1].astype(float)
        src = iq.reshape(-1, 2 * chans)
        ref = src[:, 2 * ch].astype(float) + 1j * src[:, 2 * ch + 1].astype(float)
        if Lc > 1:
            ref = signal.resample(ref, N)              # ideal periodic interpolation
        seg = y[N:2 * N]
        # integer delay by circular cross-correlation, then complex gain
        xc = np.fft.ifft(np.fft.fft(seg) * np.conj(np.fft.fft(ref)))
        lag = int(np.argmax(np.abs(xc)))
        r = np.roll(ref, lag)
        g = np.vdot(r, seg) / np.vdot(r, r)
        err = seg - g * r
        res["delay_samples"].append(lag if lag < N // 2 else lag - N)
        res["gain_db"].append(round(float(20 * np.log10(abs(g))), 3))
        res["residual_db"].append(round(float(10 * np.log10(np.sum(np.abs(err) ** 2) / np.sum(np.abs(g * r) ** 2) + 1e-30)), 1))
        if Lc == 1:
            res.setdefault("mismatched_samples", []).append(int(np.sum(np.abs(seg - r) > 0.5)))

    if sustain:                                        # endless loop, then stop
        arm(dev, 0, 0, mask)
        time.sleep(sustain)
        st = dev.read("BURST.STATUS")
        res["loop_running"] = bool(st & 2)
        res["loop_errors"] = dev.read("BURST.ERR_COUNT")
        dev.write("BURST.CTRL", 2)
        wait(lambda: not dev.read("BURST.STATUS") & 0x13, 2, "stop")

    res["pass"] = bool(max(res["residual_db"]) < -40 and res["engine_errors"] == 0 and max(map(abs, res["gain_db"])) < 0.2
                       and res.get("loop_errors", 0) == 0 and res.get("loop_running", True))
    return res


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+")
    ap.add_argument("--dev", default="/dev/xdma0")
    ap.add_argument("--loaded", action="store_true", help="do not load; DDR3 already holds the file")
    ap.add_argument("--sustain", type=float, default=2.0, help="seconds of endless loop playback (0: skip)")
    ap.add_argument("--report", help="write JSON results here")
    args = ap.parse_args()
    dev = Device.open(pcie=args.dev)
    c2h = os.open(args.dev + "_c2h_1", os.O_RDONLY)
    results = []
    try:
        for f in args.files:
            r = check(dev, c2h, f, not args.loaded, args.sustain)
            results.append(r)
            print(json.dumps(r), flush=True)
    finally:
        dev.write("BURST.CTRL", 2)
        dev.write("ORX.SRC", 0)
        dev.write("ORX.DECIM", 0)
        dev.write("TX.INTERP", 0)
        os.close(c2h)
    if args.report:
        json.dump(results, open(args.report, "w"), indent=1)
    sys.exit(0 if all(r["pass"] for r in results) else 1)


if __name__ == "__main__":
    main()
