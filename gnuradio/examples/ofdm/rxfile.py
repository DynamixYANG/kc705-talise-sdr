# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the Rx chain on a complex64 file at max speed (+ optional noise); prints stats and MS/s."""
import sys, time; sys.path.insert(0, '.')
import numpy as np
from gnuradio import gr, blocks, analog
from kc705_ofdm import *
f = sys.argv[1]; snr = float(sys.argv[2]) if len(sys.argv) > 2 else 99
x = np.fromfile(f, np.complex64); n = len(x)
rms = float(np.sqrt((abs(x) ** 2).mean()))
tb = gr.top_block(); rx = ofdm_receiver()
src = blocks.file_source(8, f, False)
if snr < 90:
    nz = analog.noise_source_c(analog.GR_GAUSSIAN, rms * 10 ** (-snr / 20), 1)
    add = blocks.add_cc(); tb.connect(src, (add, 0)); tb.connect(nz, (add, 1)); tb.connect(add, rx)
else:
    tb.connect(src, rx)
an = analyzer(); t = time.time(); tb.run(); dt = time.time() - t
rx.poll(an)
st = an.snapshot(); st['dt'] = dt
print("rx:", {k: (round(v, 6) if isinstance(v, float) else v) for k, v in st.items()})
print("rx file: %d samples in %.2f s = %.2f MS/s (real-time need 122.88)" % (n, dt, n / dt / 1e6))
