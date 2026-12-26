# SPDX-License-Identifier: MIT
"""256-QAM 5G NR test-model signal in GNU Radio: a looped source and a sampling receiver with a status panel.

Both are hierarchical blocks made of stock C++ blocks (blocks written in Python cannot run at 122.88 MSPS).
The waveform and the demodulator are in nr_tm.py.  The demodulator runs in its own process, on 2.1 ms pieces of the
stream, so loss, BER, EVM and the bit rate are sampled figures; the stream itself is continuous.
"""
import atexit, multiprocessing as mp, os, signal, tempfile, time
from collections import deque

import numpy as np
from gnuradio import blocks, gr

BPS = 8                                               # 256-QAM
SNAP = 262144                                         # samples per demodulated piece: 3 or 4 whole slots
C8 = gr.sizeof_gr_complex


class nr_tm_source(gr.hier_block2):
    """5G NR 100 MHz, TM3.1a style, 256-QAM: one 10 ms frame at 122.88 MSPS, looped.

    rms: digital level, full scale = 1; the peaks reach full scale at 0.27.
    rate_limit: 0 = as fast as the next block takes it; otherwise samples/s, for a copy that only feeds a display.
    """
    def __init__(self, rms=0.2, rate_limit=0.0):
        gr.hier_block2.__init__(self, "NR TM3.1a Source", gr.io_signature(0, 0, 0), gr.io_signature(1, 1, C8))
        from . import nr_tm
        fd, path = tempfile.mkstemp(prefix="kc705_nr_", suffix=".cf32")
        os.close(fd)
        atexit.register(lambda: os.path.exists(path) and os.remove(path))
        nr_tm.NrTm(BPS).make_waveform(path, scale=rms)
        self.file = blocks.file_source(C8, path, True)
        if rate_limit:
            self.thr = blocks.throttle(C8, rate_limit)
            self.connect(self.file, self.thr, self)
        else:
            self.file.set_min_output_buffer(1 << 18)  # 2 ms of slack before the Soapy sink
            self.connect(self.file, self)


def _worker(conn):
    signal.signal(signal.SIGINT, signal.SIG_IGN)
    os.nice(5)                                        # the sample streams go first
    from gr_kc705 import nr_tm
    m = nr_tm.NrTm(BPS)
    while True:
        try:
            x = conn.recv()
        except EOFError:
            return
        try:
            conn.send(m.demod(x))
        except Exception as e:                        # report it, keep the display running
            conn.send(dict(error=repr(e)))


class nr_tm_receiver(gr.hier_block2):
    """Demodulates pieces of the input; output: equalised constellation points; widget(): the status panel.

    counters: function returning the block with read_sensor() for the FPGA counters, or None.
    """
    def __init__(self, samp_rate=122.88e6, keep=64, counters=None):
        gr.hier_block2.__init__(self, "NR 256-QAM Receiver", gr.io_signature(1, 1, C8), gr.io_signature(1, 1, C8))
        ctx = mp.get_context("spawn")
        self._conn, child = ctx.Pipe()
        self._proc = ctx.Process(target=_worker, args=(child,), daemon=True)
        self._proc.start()
        self.samp_rate, self.keep, self.counters = samp_rate, keep, counters
        self.s2v = blocks.stream_to_vector(C8, SNAP)
        self.k1 = blocks.keep_one_in_n(C8 * SNAP, keep)
        self.probe = blocks.probe_signal_vc(SNAP)
        self.connect(self, self.s2v, self.k1, self.probe)
        self.pts = blocks.vector_source_c([0j] * 2048, True)
        self.thr = blocks.throttle(C8, 50e3)
        self.connect(self.pts, self.thr, self)
        self._win = None

    def samples(self):
        return self.s2v.nitems_written(0) * SNAP

    def piece(self):
        """the latest piece, or None"""
        if self.samples() < SNAP * self.keep:
            return None
        # probe_signal_v of GNU Radio 3.10.1 has no lock: a read during an update mixes two pieces.
        # Take the piece only if two reads agree.
        x = np.array(self.probe.level(), np.complex64)
        if not np.array_equal(x, np.array(self.probe.level(), np.complex64)):
            return None
        return x if len(x) == SNAP and x.any() else None

    def read_counters(self):
        try:
            b = self.counters() if self.counters else None
            return None if b is None else {k: int(b.read_sensor(k)) for k in ("orx_overflows", "tx_underflows")}
        except Exception as e:
            return dict(error=repr(e))

    def widget(self):
        if self._win is None:
            self._win = _panel(self)
        return self._win


def _panel(rx):
    from PyQt5 import Qt
    from . import nr_tm
    unit_bits = nr_tm.NrTm(BPS).unit_bits

    class Panel(Qt.QWidget):
        def __init__(self):
            Qt.QWidget.__init__(self)
            self.setMinimumWidth(320)
            lay = Qt.QVBoxLayout(self)
            cap = Qt.QLabel("Net bit rate (error-free slots)")
            cap.setStyleSheet("font-size:14px;")
            self.big = Qt.QLabel("-- Mb/s")
            self.big.setStyleSheet("font-size:34px; font-weight:bold; color:#0b5cad;")
            self.form = Qt.QFormLayout()
            self.val = {}
            for title, rows in (
                    ("Signal", ("Waveform", "Modulation")),
                    ("Stream", ("ORx sample rate", "Raw bit rate", "ORx overflows (FPGA)", "Tx underflows (FPGA)", "Running time")),
                    ("Demodulation (sampled)", ("Slots checked", "Error-free slots", "Slots with bit errors", "Lost slots",
                                                "Bit error rate", "EVM", "ORx level"))):
                h = Qt.QLabel(title)
                h.setStyleSheet("font-size:14px; font-weight:bold; margin-top:10px;")
                self.form.addRow(h)
                for r in rows:
                    k, v = Qt.QLabel(r), Qt.QLabel("--")
                    k.setStyleSheet("font-size:14px;")
                    v.setStyleSheet("font-size:14px;")
                    v.setTextInteractionFlags(Qt.Qt.TextSelectableByMouse)
                    self.form.addRow(k, v)
                    self.val[r] = v
            self.note = Qt.QLabel("")
            self.note.setStyleSheet("font-size:13px; color:#b00020;")
            self.note.setWordWrap(True)
            b = Qt.QPushButton("Reset statistics")
            b.clicked.connect(self.clear)
            for w in (cap, self.big):
                lay.addWidget(w)
            lay.addLayout(self.form)
            lay.addWidget(self.note)
            lay.addStretch(1)
            lay.addWidget(b)
            self.val["Waveform"].setText("5G NR, 100 MHz")
            self.val["Modulation"].setText("256-QAM, uncoded")
            self.busy, self.level, self.t0, self.zero = False, None, None, None
            self.marks = deque(maxlen=6)
            self.clear()
            self.t1 = Qt.QTimer(self); self.t1.timeout.connect(self.snapshot); self.t1.start(100)
            Qt.QTimer.singleShot(0, self.grow)

        def grow(self):                               # a window generated by GRC opens too small for the plots
            w = self.window()
            if w is not self and w.width() < 1200:
                w.resize(1580, 950)
            self.t2 = Qt.QTimer(self); self.t2.timeout.connect(self.refresh); self.t2.start(1000)

        def clear(self):
            self.sum = dict(rx=0, ok=0, bad=0, lost=0, bits=0, err=0)
            self.recent = deque(maxlen=30)
            self.zero = None

        def snapshot(self):
            if self.busy:
                if not rx._conn.poll():
                    return
                r = rx._conn.recv()
                self.busy = False
                self.note.setText("Demodulator error: " + r["error"] if "error" in r else "")
                if "error" not in r:
                    for k in self.sum:
                        self.sum[k] += r[k]
                    self.recent.append(r)
                    if len(r["points"]) >= 2048:
                        rx.pts.set_data([complex(v) for v in r["points"][:16384]])
            x = rx.piece()
            if x is not None:
                self.level = 20 * np.log10(np.sqrt((abs(x) ** 2).mean()) + 1e-12)
                rx._conn.send(x)
                self.busy = True

        def refresh(self):
            now, n = time.time(), rx.samples()
            if n == 0:
                return
            if self.t0 is None:
                self.t0 = now
            self.marks.append((now, n))
            (ta, na), (tb, nb) = self.marks[0], self.marks[-1]
            fs = (nb - na) / (tb - ta) if tb > ta else 0.0
            s, v = self.sum, self.val
            seen = s["rx"] + s["lost"]
            rseen = sum(r["rx"] + r["lost"] for r in self.recent)
            raw = fs / nr_tm.SLOT * unit_bits
            share = sum(r["ok"] for r in self.recent) / rseen if rseen else 0.0
            pct = lambda k: "%d  (%.2f %%)" % (s[k], 100 * s[k] / seen) if seen else "--"
            self.big.setText("%.1f Mb/s" % (raw * share / 1e6))
            v["ORx sample rate"].setText("%.2f MSPS" % (fs / 1e6))
            v["Raw bit rate"].setText("%.1f Mb/s" % (raw / 1e6))
            t = int(now - self.t0)
            v["Running time"].setText("%d:%02d:%02d" % (t // 3600, t // 60 % 60, t % 60))
            v["Slots checked"].setText(str(seen))
            v["Error-free slots"].setText(pct("ok"))
            v["Slots with bit errors"].setText(pct("bad"))
            v["Lost slots"].setText(pct("lost"))
            if s["bits"]:
                v["Bit error rate"].setText("%.2e" % (s["err"] / s["bits"]) if s["err"] else "0  (< %.0e)" % (1 / s["bits"]))
            if self.recent and self.recent[-1]["evm"] is not None:
                e = self.recent[-1]["evm"]
                v["EVM"].setText("%.1f dB  (%.2f %%)" % (e, 100 * 10 ** (e / 20)))
            if self.level is not None:
                v["ORx level"].setText("%.1f dBFS" % self.level)
            c = rx.read_counters()
            if c and "error" not in c:
                if self.zero is None:
                    self.zero = c
                v["ORx overflows (FPGA)"].setText(str(c["orx_overflows"] - self.zero["orx_overflows"]))
                v["Tx underflows (FPGA)"].setText(str(c["tx_underflows"] - self.zero["tx_underflows"]))
            elif c:
                v["ORx overflows (FPGA)"].setText("read failed")
                v["Tx underflows (FPGA)"].setText("read failed")

    return Panel()
