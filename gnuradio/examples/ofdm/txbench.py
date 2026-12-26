# SPDX-License-Identifier: GPL-3.0-or-later
import sys, time; sys.path.insert(0, '.')
from gnuradio import gr, blocks
from kc705_ofdm import *
n = int(float(sys.argv[1]))
tb = gr.top_block(); tx = ofdm_transmitter(0.2)
tb.connect(tx, blocks.head(8, n), blocks.null_sink(8))
t = time.time(); tb.run(); dt = time.time() - t
print("tx (null sink): %d samples in %.2f s = %.2f MS/s" % (n, dt, n / dt / 1e6))
