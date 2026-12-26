#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Try the FPGA TPL DDS and the Talise Tx NCO (kc705-cfgd ops TX_SRC / TX_DDS / TX_NCO) and look for the tone
in ORx ADC captures, with DDR3 playback of the same tone as the level reference. With the RF ports not cabled
only board leakage reaches the ORx. Set the Tx1 attenuation to what you want first; PCIe only."""
import os
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import loopback_check as lc  # noqa: E402

FS = 491.52e6
N = 1 << 20
DDS_F = 17e6
NCO_KHZ = -31000


def capture(dev, c2h):
    """ORx ADC samples through the DDR3 capture"""
    dev.write("BURST.CTRL", 2)
    time.sleep(0.01)
    dev.write("ORX.CTRL", 0)
    dev.write("ORX.SRC", 0)
    dev.write("ORX.DECIM", 0)
    dev.write("ORX.CHAN_MASK", 1)
    dev.write("ORX.FORMAT", 0)
    dev.write("BURST.ORX_BASE", dev.read("BURST.DDR_SIZE") // 2)
    dev.write("BURST.ORX_LEN", 4 * N)
    dev.write("BURST.MODE", 0b110)
    dev.write("BURST.CTRL", 1)
    lc.wait(lambda: dev.read("BURST.STATUS") & 4, 3, "capture")
    raw = np.frombuffer(lc.cfg_readback(dev, c2h, 4 * N), np.int16).astype(float)
    return (raw[0::2] + 1j * raw[1::2]) / 32768


def spectrum(x):
    seg = 1 << 16
    w = np.blackman(seg)
    p = np.mean([np.abs(np.fft.fft(x[i:i + seg] * w)) ** 2 for i in range(0, len(x), seg)], axis=0)
    return 10 * np.log10(p / w.sum() ** 2 + 1e-30)


def tone(db, f):
    """peak dBFS within +-30 kHz of f, and the median floor"""
    k = int(round(f / FS * len(db))) % len(db)
    return round(float(max(db[(k + i) % len(db)] for i in range(-4, 5))), 1)


def rpc(dev, op, *args):
    return dev.rpc.call(op, [a & 0xFFFFFFFF for a in args])


def main():
    dev = lc.Device.open(pcie="/dev/xdma0")
    c2h = os.open("/dev/xdma0_c2h_1", os.O_RDONLY)

    def ddr_cw():
        """DDR3 playback of a -6 dBFS tone, captured while it plays"""
        t = np.arange(491520) / FS
        x = (10 ** (-6 / 20) * np.exp(2j * np.pi * DDS_F * t)).astype(np.complex64)
        dev.write("BURST.CTRL", 2)
        time.sleep(0.02)
        dev.burst_load(lc.to_iq16(x).tobytes(), 1)
        dev.write("ORX.SRC", 0)
        dev.write("ORX.DECIM", 0)
        lc.arm(dev, 16, N, 1)
        lc.wait(lambda: dev.read("BURST.STATUS") & 4, 3, "play + capture")
        raw = np.frombuffer(lc.cfg_readback(dev, c2h, 4 * N), np.int16).astype(float)
        dev.write("BURST.CTRL", 2)
        return spectrum((raw[0::2] + 1j * raw[1::2])[N // 2:] / 32768)

    ok = []

    def expect(label, db, f, level=None):
        """tone at f (and not at -f); level: dBFS it should be within 3 dB of"""
        a, b = tone(db, f), tone(db, -f)
        good = a > np.median(db) + 25 and a > b + 15 and (level is None or abs(a - level) < 3)
        ok.append(good)
        print("%-30s %+.0f MHz %7.1f   mirror %7.1f   floor %.1f   %s"
              % (label, f / 1e6, a, b, np.median(db), "PASS" if good else "FAIL"), flush=True)
        return a

    try:
        ref = expect("DDR3 playback -6 dBFS", ddr_cw(), DDS_F)
        rpc(dev, 0xB0, 0, 0)
        for hz in (DDS_F, -DDS_F):
            rpc(dev, 0xB1, 0, 0, int(hz), (int(hz) >> 32), -6000, 90000, 1)
            time.sleep(0.3)
            expect("DDS -6 dBFS %+.0f MHz" % (hz / 1e6), spectrum(capture(dev, c2h)), hz, ref)
            rpc(dev, 0xB1, 0, 0, int(hz), (int(hz) >> 32), -6000, 90000, 0)
        rpc(dev, 0xB0, 0, 2)
        expect("DDR3 playback after DDS", ddr_cw(), DDS_F, ref)
        rpc(dev, 0x85, 1, NCO_KHZ, 0)
        time.sleep(0.3)
        expect("Talise NCO %+.0f MHz" % (NCO_KHZ / 1e3), spectrum(capture(dev, c2h)), NCO_KHZ * 1e3)
        rpc(dev, 0x85, 0, 0, 0)
        time.sleep(0.3)
        db = spectrum(capture(dev, c2h))
        off = tone(db, NCO_KHZ * 1e3) < np.median(db) + 10
        ok.append(off)
        print("%-30s %s" % ("Talise NCO off", "PASS" if off else "FAIL"))
        expect("DDR3 playback after NCO", ddr_cw(), DDS_F, ref)
    finally:
        os.close(c2h)
    sys.exit(0 if ok and all(ok) else 1)


if __name__ == "__main__":
    main()
