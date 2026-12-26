#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Headless GNU Radio flowgraph: signal source -> KC705 Tx, KC705 ORx -> FFT -> peak report.

Needs the board on PCIe.  With --dev you can point at another device string (e.g. the simulator:
--dev driver=kc705,transport=mock).  The Tx tone leaks into the ORx over RF (use_case dpd_2t1r, ORx LO = Tx LO).
"""
import argparse, sys, time
import numpy as np
from gnuradio import gr, blocks, analog
sys.path.insert(0, __import__("os").path.join(__import__("os").path.dirname(__file__), ".."))
from gr_kc705 import kc705_source, kc705_sink, DEFAULT_DEV


class Loopback(gr.top_block):
    def __init__(self, a):
        gr.top_block.__init__(self, "KC705 loopback")
        self.sig = analog.sig_source_c(a.rate, analog.GR_COS_WAVE, a.tone, a.amp, 0)
        self.snk = kc705_sink(a.rate, a.freq, a.txgain, dev=a.dev)
        self.src = kc705_source(a.rate, a.freq, a.rxgain, "ORX1", dev=a.dev, orx_source=a.source)
        self.vec = blocks.vector_sink_c()
        self.head = blocks.head(gr.sizeof_gr_complex, int(a.rate * a.seconds))
        self.connect(self.sig, self.snk)
        self.connect(self.src, self.head, self.vec)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dev", default=DEFAULT_DEV)
    ap.add_argument("--rate", type=float, default=61.44e6)
    ap.add_argument("--freq", type=float, default=2.4e9)
    ap.add_argument("--tone", type=float, default=1e6)
    ap.add_argument("--amp", type=float, default=0.5)
    ap.add_argument("--txgain", type=float, default=-10)
    ap.add_argument("--rxgain", type=float, default=0)
    ap.add_argument("--source", default="jesd")
    ap.add_argument("--seconds", type=float, default=0.5)
    a = ap.parse_args()
    tb = Loopback(a)
    tb.start()
    time.sleep(a.seconds + 3)          # head ends the capture after rate*seconds samples
    tb.stop(); tb.wait()
    x = np.array(tb.vec.data(), dtype=np.complex64)
    n = 1 << 16
    seg = x[: len(x) // n * n].reshape(-1, n)
    psd = (np.abs(np.fft.fftshift(np.fft.fft(seg * np.hanning(n), axis=1), axes=1)) ** 2).mean(0)
    f = np.fft.fftshift(np.fft.fftfreq(n, 1 / a.rate)); db = 10 * np.log10(psd + 1e-30); p = db.argmax()
    ex = np.abs(f) > 200e3                      # ignore the ORx DC offset
    q = np.where(ex)[0][db[ex].argmax()]
    print(f"{len(x)} samples; strongest bin {f[p]/1e6:+.4f} MHz; strongest outside +-200 kHz (the tone): {f[q]/1e6:+.4f} MHz, {db[q]-np.median(db):.1f} dB above median floor")


if __name__ == "__main__":
    main()
