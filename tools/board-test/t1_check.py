#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Board check for bitstream 5be7b3f + FW v1.7 (T1): TX.SRC_SEL routing of a 1-channel DDR3 buffer, and the
Talise digital Tx power RPC (TX_SAMPLE_POWER).
  - SYS.FEATURES bit 11, TX.SRC_SEL write / read back
  - plays tools/txinj waveform cw_10mhz (1 channel) with SRC_SEL = 3 / 1 / 2 and captures the played words
    (ORX.SRC = 4, 2 channels): both channels equal the file / only one channel carries it, the other is zero
  - TX_SAMPLE_POWER with the same tone on both channels, and with Tx silent
Needs PCIe, an initialised radio. The Tx output is left at whatever TX_ATTEN is set (bench: 20 dB pad to ORx)."""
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

WAVE = os.path.expanduser("~/work/tx-inj-waveforms/cw_10mhz.cf32")
DEV = "/dev/xdma0"


def db(p):
    return None if p == 0 else round(10 * np.log10(p / 32768.0), 2)


def main():
    out = {}
    dev = Device.open(pcie=DEV)
    c2h = os.open(DEV + "_c2h_1", os.O_RDONLY)
    ok = True
    try:
        feat = dev.read("SYS.FEATURES")
        out["features"] = hex(feat)
        ok &= bool(feat & 0x800)
        for v in (0, 1, 2, 3, 0):
            dev.write("TX.SRC_SEL", v)
            assert dev.read("TX.SRC_SEL") == v, "SRC_SEL readback"
        out["src_sel_rw"] = "ok"

        x = np.fromfile(WAVE, np.complex64)
        n = len(x)
        iq = lc.to_iq16(x)
        dev.write("BURST.CTRL", 2)
        lc.wait(lambda: not dev.read("BURST.STATUS") & 0x13, 2, "engine idle")
        dev.write("ORX.CTRL", 0)
        dev.write("TX.INTERP", 0)
        dev.write("TX.CHAN_MASK", 1)
        dev.burst_load(iq.tobytes(), 1)
        dev.write("BURST.TX_BASE", 0)
        dev.write("BURST.TX_LEN", 4 * n)
        dev.write("ORX.SRC", 4)
        cap = 1 << 14
        res = {}
        for sel in (3, 1, 2):
            dev.write("TX.SRC_SEL", sel)
            dev.write("ORX.CHAN_MASK", 3)
            dev.write("ORX.FORMAT", 0)
            dev.write("BURST.ORX_BASE", dev.read("BURST.DDR_SIZE") // 2)
            dev.write("BURST.ORX_LEN", cap * 8)
            dev.write("BURST.TX_REPEAT", 3)
            dev.t.write64(lc.dev_reg("BURST.TRIG_TIME_LO"), 0)
            dev.write("BURST.MODE", 0b111)
            dev.write("BURST.CTRL", 1)
            lc.wait(lambda: dev.read("BURST.STATUS") & 4, 5, "play + capture, status 0x%x" % dev.read("BURST.STATUS"))
            raw = np.frombuffer(lc.cfg_readback(dev, c2h, cap * 8), np.int16).reshape(-1, 4)
            c0 = raw[:, 0].astype(float) + 1j * raw[:, 1]
            c1 = raw[:, 2].astype(float) + 1j * raw[:, 3]
            p0, p1 = float(np.mean(abs(c0) ** 2)), float(np.mean(abs(c1) ** 2))
            r = dict(rms0=round(p0 ** .5, 1), rms1=round(p1 ** .5, 1), equal=bool(np.array_equal(c0, c1)),
                     errors=dev.read("BURST.ERR_COUNT"))
            pk = np.argmax(abs(np.fft.fft(c0 if p0 else c1))) * 491.52 / len(c0)
            r["tone_MHz"] = round(float(pk if pk < 245.76 else pk - 491.52), 2)
            res[sel] = r
            dev.write("BURST.CTRL", 2)
            lc.wait(lambda: not dev.read("BURST.STATUS") & 0x13, 2, "stop")
        out["routing"] = res
        ok &= res[3]["equal"] and res[3]["rms0"] > 1000
        ok &= res[1]["rms0"] > 1000 and res[1]["rms1"] == 0
        ok &= res[2]["rms1"] > 1000 and res[2]["rms0"] == 0

        # digital power through Talise: DDR3 playback on both channels, radio Tx on
        rpc = dev.rpc
        rpc.call("PA_PROT_SET", [1, 8, 8191, 0, 0])
        rpc.call("TX_ENABLE", [3])
        dev.write("ORX.SRC", 0)
        dev.write("TX.SRC_SEL", 3)
        _, idle = rpc.call("TX_SAMPLE_POWER")
        dev.write("BURST.ORX_LEN", 0)
        dev.write("BURST.MODE", 0b101)
        dev.write("BURST.TX_REPEAT", 0)
        dev.write("BURST.CTRL", 1)
        time.sleep(0.5)
        _, play = rpc.call("TX_SAMPLE_POWER")
        dev.write("BURST.CTRL", 2)
        lc.wait(lambda: not dev.read("BURST.STATUS") & 0x13, 2, "stop")
        time.sleep(0.2)
        _, after = rpc.call("TX_SAMPLE_POWER")
        out["tx_sample_power"] = dict(idle=[idle[0], db(idle[1]), db(idle[2])], playing=[play[0], db(play[1]), db(play[2])],
                                      stopped=[after[0], db(after[1]), db(after[2])])
        ok &= play[0] == 1 and play[1] > 100 and play[2] > 100 and play[1] > 20 * max(1, idle[1])
    finally:
        dev.write("BURST.CTRL", 2)
        dev.write("ORX.SRC", 0)
        dev.write("TX.SRC_SEL", 0)
        os.close(c2h)
    out["pass"] = bool(ok)
    print(json.dumps(out, indent=1))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
