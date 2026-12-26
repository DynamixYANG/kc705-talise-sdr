#!/usr/bin/env python3
"""GNU Radio: kc705_source (gr-soapy) -> head -> null_sink, ORx only; prints samples and time."""
import sys, os, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "gnuradio"))
from gnuradio import gr, blocks
from gr_kc705 import kc705_source
rate = float(sys.argv[1]); secs = float(sys.argv[2])
tb = gr.top_block(); src = kc705_source(rate, 2.4e9, 0.0, "ORX1", dev="driver=kc7x5,transport=pcie")
n = int(rate * secs); tb.connect(src, blocks.head(8, n), blocks.null_sink(8))
t = time.time(); tb.run(); dt = time.time() - t
print(f"RESULT gr-soapy ORx->null rate={rate/1e6} samples={n} time={dt:.2f}s achieved={n/dt/1e6:.2f} MS/s ratio={n/dt/rate:.4f}")
