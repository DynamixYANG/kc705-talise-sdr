# SPDX-License-Identifier: GPL-3.0-or-later
import sys, time, numpy as np
sys.path.insert(0, '.')
from gnuradio import gr, blocks, channels
from kc705_ofdm import *
fs = 122.88e6
FOFF = float(sys.argv[3]) if len(sys.argv) > 3 else 500.0
snr = float(sys.argv[1]) if len(sys.argv) > 1 else 45
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 5
class Sim(gr.top_block):
    def __init__(s):
        gr.top_block.__init__(s)
        s.tx = ofdm_transmitter(0.2)
        s.rms = blocks.rms_cf(0.0001)
        s.thr = blocks.throttle(gr.sizeof_gr_complex, fs * 0.5, True)  # half real time in sim (host speed check separate)
        # noise voltage for SNR relative to rms 0.2 signal
        nv = 0.2 * 10 ** (-snr / 20)
        s.ch = channels.channel_model(nv, FOFF / fs, 1.0, [1.0], 0.0)   # noise voltage, freq offset (Hz/fs), timing eps, taps, seed
        s.delay = blocks.delay(gr.sizeof_gr_complex, 37)
        s.rx = ofdm_receiver()
        s.connect(s.tx, s.thr, s.delay, s.ch, s.rx)
tb = Sim(); an = analyzer(); tb.start()
t_end = time.time() + secs
while time.time() < t_end:
    time.sleep(0.5); tb.rx.poll(an)
tb.rx.poll(an)
print({k: (round(v, 6) if isinstance(v, float) else v) for k, v in an.snapshot().items()})
tb.stop(); tb.wait()
