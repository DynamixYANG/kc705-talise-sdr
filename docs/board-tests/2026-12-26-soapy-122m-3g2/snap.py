#!/usr/bin/env python3
"""Loop the nr256 test-model waveform (rms 0.25) to Tx (gain 0 dB) and record 8 x 262144 consecutive ORx samples (CS16-scaled to int16, full scale 32768).
usage: snap.py <out.npz> ; 3.2 GHz, 122.88 MSPS, ORX1; the LO is NOT retuned by calibration here (plain Soapy setFrequency to the same value)."""
import sys, os, time
sys.path.insert(0, os.path.expanduser("~/work/ofdm-gr/gnuradio")); sys.path.insert(0, os.path.expanduser("~/work/ofdm-gr/gnuradio/examples/ofdm"))
import numpy as np
from gnuradio import gr, blocks
from gr_kc705 import kc705_source, kc705_sink
import nr_tm
rate = 122.88e6; freq = 3.2e9; N = 262144; P = 8
wave = "/tmp/claude-1000/s/628811882421/scratchpad/nr256_rms25.cf32"
nr_tm.NrTm(8).make_waveform(wave, scale=0.25)
dev = "driver=kc7x5,transport=pcie"
tb = gr.top_block()
src = blocks.file_source(8, wave, True); snk = kc705_sink(rate, freq, 0.0, dev=dev)
rx = kc705_source(rate, freq, 0.0, "ORX1", dev=dev)
skip = blocks.skiphead(8, int(rate * 15)); head = blocks.head(8, N * P); vs = blocks.vector_sink_c()
tb.connect(src, snk); tb.connect(rx, skip, head, vs)
t = time.time(); tb.start()
while len(vs.data()) < N * P and time.time() - t < 120: time.sleep(0.5)
tb.stop(); tb.wait(); print("capture done in %.1f s" % (time.time() - t), flush=True)
x = np.array(vs.data(), np.complex64)
xi = np.clip(np.rint(np.stack([x.real, x.imag], -1) * 32768), -32768, 32767).astype(np.int16).reshape(P, N, 2)
np.savez(sys.argv[1], x=xi)
print("saved", xi.shape, xi.dtype, "rms (FS=1):", float(np.sqrt((x.real ** 2 + x.imag ** 2).mean())), "peak", float(np.abs(x).max()))
