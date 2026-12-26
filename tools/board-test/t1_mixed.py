#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Mixed sources on the board (bitstream with TX.SRC_SEL): Tx1 = DDR3 playback (cw_10mhz, 1 channel),
Tx2 = host stream (25 MHz tone over PCIe H2C, 1 channel, TX.CHAN_MASK = 2), both started at the same device time.
Capture of the played words (ORX.SRC = 4, 2 channels): channel 0 must carry the 10 MHz tone, channel 1 the 25 MHz tone."""
import json
import os
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "../kc705ctl"))
sys.path.insert(0, os.path.join(HERE, "../txinj"))
import loopback_check as lc  # noqa: E402
from kc705ctl.device import Device  # noqa: E402
from kc705ctl.transport import FLAG_EOB, FLAG_HAS_TIME, FLAG_SOB, PKT_TX  # noqa: E402
from kc705ctl.transport import pack_header  # noqa: E402

DEV = "/dev/xdma0"
FS = 491.52e6


def peak_mhz(x):
    s = np.abs(np.fft.fft(x * np.hanning(len(x))))
    k = int(np.argmax(s))
    f = k * FS / len(x) / 1e6
    return round(f if f < FS / 2e6 else f - FS / 1e6, 2)


def main():
    dev = Device.open(pcie=DEV)
    c2h = os.open(DEV + "_c2h_1", os.O_RDONLY)
    out = {}
    try:
        n = 1 << 14
        x = np.fromfile(os.path.expanduser("~/work/tx-inj-waveforms/cw_10mhz.cf32"), np.complex64)
        dev.write("BURST.CTRL", 2)
        lc.wait(lambda: not dev.read("BURST.STATUS") & 0x13, 2, "engine idle")
        dev.write("ORX.CTRL", 0)
        dev.write("TX.INTERP", 0)
        dev.burst_load(lc.to_iq16(x).tobytes(), 1)           # DDR3 buffer, channel mask 1 only for the load
        dev.write("BURST.TX_BASE", 0)
        dev.write("BURST.TX_LEN", 4 * len(x))
        dev.write("TX.SRC_SEL", 1)                           # Tx1 = DDR module, Tx2 = host stream
        dev.write("TX.CHAN_MASK", 2)                         # the host stream is 1-channel, on Tx2
        dev.write("ORX.SRC", 4)
        dev.write("ORX.CHAN_MASK", 3)
        dev.write("ORX.FORMAT", 0)
        dev.write("BURST.ORX_BASE", dev.read("BURST.DDR_SIZE") // 2)
        dev.write("BURST.ORX_LEN", n * 8)
        dev.write("BURST.TX_REPEAT", 1)
        t = np.arange(n * 2)
        host = (8000 * np.exp(2j * np.pi * 25e6 / FS * t)).astype(np.complex64)
        hs = np.empty(len(host) * 2, np.int16)
        hs[0::2], hs[1::2] = host.real.astype(np.int16), host.imag.astype(np.int16)
        payload = hs.tobytes()
        now = dev.read("TIME.NOW_LO") | (dev.read("TIME.NOW_HI") << 32)
        T = ((now + int(0.02 * FS)) & ~3)                    # 20 ms ahead
        dev.t.write64(lc.dev_reg("BURST.TRIG_TIME_LO"), T)
        dev.write("BURST.MODE", 0b011)                       # timed play + capture
        dev.write("BURST.CTRL", 1)
        dev.claim()
        link = dev.t.open_tx()
        dev.write("TX.CTRL", 1)
        step = 8160
        pk = [payload[o:o + step] for o in range(0, len(payload), step)]
        for i, p in enumerate(pk):
            fl = (FLAG_SOB | FLAG_HAS_TIME if i == 0 else 0) | (FLAG_EOB if i == len(pk) - 1 else 0)
            link.send(pack_header(PKT_TX, 2, 0, fl, i, len(p), T if i == 0 else 0) + p, i)
        lc.wait(lambda: dev.read("BURST.STATUS") & 4, 5, "play + capture, status 0x%x" % dev.read("BURST.STATUS"))
        time.sleep(0.05)
        out["tx"] = dict(underflows=dev.read("TX.UNDERFLOWS"), late=dev.read("TX.LATE"), seqerr=dev.read("TX.SEQ_ERRS"),
                         burst_err=dev.read("BURST.ERR_COUNT"))
        link.close()
        raw = np.frombuffer(lc.cfg_readback(dev, c2h, n * 8), np.int16).reshape(-1, 4)
        c0 = raw[:, 0].astype(float) + 1j * raw[:, 1]
        c1 = raw[:, 2].astype(float) + 1j * raw[:, 3]
        out["ch0"] = dict(rms=round(float(np.sqrt(np.mean(abs(c0) ** 2))), 1), tone_MHz=peak_mhz(c0))
        out["ch1"] = dict(rms=round(float(np.sqrt(np.mean(abs(c1) ** 2))), 1), tone_MHz=peak_mhz(c1))
        ok = (abs(out["ch0"]["tone_MHz"] - 10) < 0.1 and out["ch0"]["rms"] > 1000 and
              abs(out["ch1"]["tone_MHz"] - 25) < 0.1 and out["ch1"]["rms"] > 1000)
        out["pass"] = bool(ok)
    finally:
        dev.write("TX.CTRL", 0)
        dev.write("BURST.CTRL", 2)
        dev.write("ORX.SRC", 0)
        dev.write("TX.SRC_SEL", 0)
        dev.write("TX.CHAN_MASK", 3)
        os.close(c2h)
    print(json.dumps(out, indent=1))
    sys.exit(0 if out.get("pass") else 1)


if __name__ == "__main__":
    main()
