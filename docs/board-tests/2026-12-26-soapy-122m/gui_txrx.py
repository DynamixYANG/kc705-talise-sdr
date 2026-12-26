#!/usr/bin/env python3
"""Qt GUI: cosine -> KC705 Tx, KC705 ORx -> spectrum + waterfall + measured rate.  Closes itself after --secs."""
import sys, os, argparse, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "gnuradio"))
from PyQt5 import Qt
import sip
from gnuradio import gr, blocks, analog, qtgui
from gr_kc705 import kc705_source, kc705_sink
ap = argparse.ArgumentParser()
ap.add_argument("--dev", default="driver=kc7x5,transport=pcie")
ap.add_argument("--rate", type=float, default=122.88e6)
ap.add_argument("--freq", type=float, default=2.4e9)
ap.add_argument("--tone", type=float, default=1e6)
ap.add_argument("--amp", type=float, default=0.5)
ap.add_argument("--txgain", type=float, default=-10)
ap.add_argument("--secs", type=float, default=60)
ap.add_argument("--no-tx", action="store_true")
a = ap.parse_args()

class Top(gr.top_block, Qt.QWidget):
    def __init__(s):
        gr.top_block.__init__(s, "KC705 Tx/ORx")
        Qt.QWidget.__init__(s); s.setWindowTitle("KC705 Tx/ORx %.2f MSPS" % (a.rate / 1e6))
        lay = Qt.QVBoxLayout(s)
        s.src = kc705_source(a.rate, a.freq, 0.0, "ORX1", dev=a.dev)
        s.fs = qtgui.freq_sink_c(8192, 5, a.freq, a.rate, "ORx spectrum", 1, None)
        s.fs.set_update_time(0.1); s.fs.set_y_axis(-120, 0); s.fs.enable_grid(True)
        s.wf = qtgui.waterfall_sink_c(2048, 5, a.freq, a.rate, "ORx waterfall", 1, None)
        s.wf.set_update_time(0.1); s.wf.set_intensity_range(-120, 0)
        s.rate = blocks.probe_rate(gr.sizeof_gr_complex, 2000, 0.2)
        s.connect(s.src, s.fs); s.connect(s.src, s.wf); s.connect(s.src, s.rate)
        for w in (s.fs, s.wf): lay.addWidget(sip.wrapinstance(w.qwidget(), Qt.QWidget))
        s.lbl = Qt.QLabel("rate: -"); lay.addWidget(s.lbl)
        if not a.no_tx:
            s.sig = analog.sig_source_c(a.rate, analog.GR_COS_WAVE, a.tone, a.amp, 0)
            s.snk = kc705_sink(a.rate, a.freq, a.txgain, dev=a.dev)
            s.connect(s.sig, s.snk)
        s.t = Qt.QTimer(); s.t.timeout.connect(s.tick); s.t.start(1000); s.t0 = time.time()
    def tick(s):
        r = s.rate.rate() / 1e6
        s.lbl.setText("ORx measured rate %.2f MS/s (nominal %.2f)  t=%.0f s" % (r, a.rate / 1e6, time.time() - s.t0))
        print("t=%.0f rate=%.2f MS/s" % (time.time() - s.t0, r), flush=True)
        if time.time() - s.t0 > a.secs: Qt.QApplication.quit()
app = Qt.QApplication(sys.argv); tb = Top(); tb.start(); tb.show(); app.exec_(); tb.stop(); tb.wait()
