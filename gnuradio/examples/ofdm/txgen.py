# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate N samples of Tx signal into a file (complex64), unthrottled; prints MS/s."""
import sys, time; sys.path.insert(0, '.')
import numpy as np
from gnuradio import gr, blocks
from kc705_ofdm import *
n = int(float(sys.argv[1])); out = sys.argv[2]
tb = gr.top_block(); tx = ofdm_transmitter(0.2)
tb.connect(tx, blocks.head(8, n), blocks.file_sink(8, out))
t = time.time(); tb.run(); dt = time.time() - t
print("tx gen: %d samples in %.2f s = %.2f MS/s (real-time need 122.88)" % (n, dt, n / dt / 1e6))
