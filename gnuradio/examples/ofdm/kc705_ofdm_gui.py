#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""1024-QAM OFDM over the KC705, live GNU Radio GUI (full band at 122.88 MSPS).

  file_source (looped OFDM waveform made by the GNU Radio modem) -> kc705_sink (Soapy, Tx1)
  kc705_source (Soapy, ORx) -> QT spectrum + waterfall
                            -> every 64th block of 2.1 ms -> demodulated in a second process -> QT constellation, statistics

The stream itself is continuous at the full rate.  The demodulator is not: a PC core handles about 5 MS/s, so BER,
packet loss and EVM come from samples of the stream, and the bit rate shown is
    measured ORx sample rate / samples per frame * payload bits per frame * share of error-free packets.

--wave nr256 / nr1024 sends a 5G NR 100 MHz test-model style signal instead (nr_tm.py); a "packet" is then one slot.

Without the board:  kc705_ofdm_gui.py --sim [--snr 45]
"""
import argparse, json, multiprocessing as mp, os, signal, sys, tempfile, time
from collections import deque
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "..")]
import numpy as np

SNAP = 262144                                         # samples per demodulated piece (about 29 frames, 2.1 ms)
SNAP_KEEP = 64                                        # one piece out of 64 (every 0.14 s) is offered to the demodulator
NFFT = 4096


def demod_worker(conn, workfile, wave_name):
    signal.signal(signal.SIGINT, signal.SIG_IGN)
    os.nice(5)                                        # the sample streams go first
    import ofdm_wave
    wave = ofdm_wave.wave_by_name(wave_name)
    while True:
        x = conn.recv()
        if x is None:
            return
        try:
            conn.send(wave.demod(x, workfile))
        except Exception as e:                        # report it, keep the display running
            conn.send(dict(error=repr(e)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dev", default="driver=kc705,transport=pcie")
    ap.add_argument("--wave", choices=("ofdm", "nr256", "nr1024"), default="nr256",
                    help="ofdm = GNU Radio modem, 1024-QAM; nr256 / nr1024 = 5G NR 100 MHz, TM3.1a / TM3.1b style (made for 122.88 MSPS)")
    ap.add_argument("--rate", type=float, default=122.88e6)
    ap.add_argument("--freq", type=float, default=2.4e9)
    ap.add_argument("--txgain", type=float, default=-10.0, help="minus the Tx attenuation, dB")
    ap.add_argument("--rms", type=float, default=0.2, help="digital RMS of the waveform, full scale = 1; above 0.25 the peaks clip")
    ap.add_argument("--rt", action="store_true", help="realtime priority for the flowgraph threads (gave more Tx underflows on the bench, not fewer)")
    ap.add_argument("--rxgain", type=float, default=0.0)
    ap.add_argument("--antenna", default="ORX1", help="ORX1 = cabled to Tx through 20 dB")
    ap.add_argument("--seconds", type=float, default=0, help="stop by itself after this time (0 = until closed)")
    ap.add_argument("--log", default="", help="one JSON line per second; NR waves also write errors and EVM per subcarrier to <log>.npz")
    ap.add_argument("--shot", default="", help="save a screenshot of the window here just before stopping")
    ap.add_argument("--sim", action="store_true", help="no board: waveform + noise, throttled")
    ap.add_argument("--snr", type=float, default=45.0, help="--sim only")
    a = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="kc705_ofdm_")
    # the worker must exist before any flowgraph thread does
    ctx = mp.get_context("spawn")
    conn, child = ctx.Pipe()
    worker = ctx.Process(target=demod_worker, args=(child, os.path.join(tmp, "snap.cf32"), a.wave), daemon=True)
    worker.start()

    from PyQt5 import Qt
    import sip
    from gnuradio import gr, blocks, qtgui, analog
    from gnuradio.fft import window
    import ofdm_wave
    W = ofdm_wave.wave_by_name(a.wave)
    unit = "packets" if a.wave == "ofdm" else "slots"

    wave = os.path.join(tmp, "wave.cf32")
    W.make_waveform(wave, scale=a.rms)

    class Flowgraph(gr.top_block):
        def __init__(self):
            gr.top_block.__init__(self, "KC705 " + W.name)
            c8 = gr.sizeof_gr_complex
            self.wave = blocks.file_source(c8, wave, True)
            if a.sim:
                thr = blocks.throttle(c8, a.rate)
                # LO leakage of the ORx as measured on the bench: -28.7 dBFS at 0 Hz, 18 dB above the signal
                leak = blocks.add_const_cc(0.0367)
                att = blocks.multiply_const_cc(10 ** (-32.5 / 20))
                self.connect(self.wave, thr, att, leak)
                if a.snr < 90:                        # the noise source is slow (a few MS/s); --snr 99 leaves it out
                    self.rxhead = blocks.add_cc()
                    noise = analog.noise_source_c(analog.GR_GAUSSIAN, 0.2 * 10 ** (-(a.snr + 32.5) / 20), 1)
                    self.connect(leak, (self.rxhead, 0))
                    self.connect(noise, (self.rxhead, 1))
                else:
                    self.rxhead = leak
                self.src = self.snk = None
            else:
                from gr_kc705 import kc705_source, kc705_sink
                self.snk = kc705_sink(a.rate, a.freq, a.txgain, dev=a.dev)
                self.src = kc705_source(a.rate, a.freq, a.rxgain, a.antenna, dev=a.dev)
                self.connect(self.wave, self.snk)
                self.rxhead = self.src

            def thin(src, n, keep):
                """whole blocks of n consecutive samples, one out of keep: full bandwidth, less work"""
                s2v, k1 = blocks.stream_to_vector(c8, n), blocks.keep_one_in_n(c8 * n, keep)
                self.connect(src, s2v, k1)
                return s2v, k1

            keep = max(1, int(round(a.rate / NFFT / 400)))       # about 400 spectra per second
            self.txspec = qtgui.freq_sink_c(NFFT, window.WIN_BLACKMAN_hARRIS, a.freq, a.rate, "Tx spectrum (digital baseband)", 1, None)
            self.rxspec = qtgui.freq_sink_c(NFFT, window.WIN_BLACKMAN_hARRIS, a.freq, a.rate, "ORx spectrum", 1, None)
            self.wfall = qtgui.waterfall_sink_c(NFFT, window.WIN_BLACKMAN_hARRIS, a.freq, a.rate, "ORx waterfall", 1, None)
            for s in (self.txspec, self.rxspec):
                s.set_y_axis(-130, -20)
                s.set_fft_average(0.05)
                s.enable_grid(True)
                s.enable_autoscale(False)
                s.set_update_time(0.1)
            self.wfall.set_intensity_range(-120, -40)
            self.wfall.set_update_time(0.1)
            _, rk = thin(self.rxhead, NFFT, keep)
            rv = blocks.vector_to_stream(c8, NFFT)
            self.wave.set_min_output_buffer(1 << 18)              # ms of slack between the disk/page cache and the Soapy sink
            # The Tx spectrum reads the same file through its own slow source: a branch off the live stream made the
            # Soapy sink wait for the display now and then (Tx underflows).
            self.connect(blocks.file_source(c8, wave, True), blocks.throttle(c8, a.rate / keep), self.txspec)
            self.connect(rk, rv, self.rxspec)
            self.connect(rv, self.wfall)

            self.counter, sk = thin(self.rxhead, SNAP, SNAP_KEEP)
            self.probe = blocks.probe_signal_vc(SNAP)
            self.connect(sk, self.probe)

            self.pts = blocks.vector_source_c([0j] * 2048, True)  # latest equalised points, replaced from the GUI
            self.const = qtgui.const_sink_c(4096, "ORx constellation (equalised)", 1, None)
            self.const.set_x_axis(-1.45, 1.45)
            self.const.set_y_axis(-1.45, 1.45)
            self.const.set_line_style(0, 0)
            self.const.set_line_marker(0, 0)
            self.const.set_line_width(0, 1)
            self.const.enable_autoscale(False)
            self.const.set_update_time(0.2)
            self.connect(self.pts, blocks.throttle(c8, 50e3), self.const)

        def rx_samples(self):
            return self.counter.nitems_written(0) * SNAP

        def sensors(self):
            if self.src is None:
                return None
            try:
                return {k: int(self.src.src.read_sensor(k)) for k in ("orx_overflows", "tx_underflows")}
            except Exception as e:
                return dict(error=repr(e))

    def qw(s):
        return sip.wrapinstance(s.qwidget() if hasattr(s, "qwidget") else s.pyqwidget(), Qt.QWidget)

    class Window(Qt.QWidget):
        def __init__(self, tb):
            Qt.QWidget.__init__(self)
            self.tb = tb
            self.setWindowTitle("KC705 + ADRV9008   %s   %.2f MSPS" % (W.name, a.rate / 1e6))
            self.resize(1500, 900)
            g = Qt.QGridLayout(self)
            self.big = Qt.QLabel("-- Mb/s")
            self.big.setStyleSheet("font-size:34px; font-weight:bold; color:#0b5cad;")
            self.txt = Qt.QLabel("Starting")
            self.txt.setStyleSheet("font-size:14px;")
            self.txt.setTextInteractionFlags(Qt.Qt.TextSelectableByMouse)
            self.txt.setAlignment(Qt.Qt.AlignTop)
            side = Qt.QVBoxLayout()
            cap = Qt.QLabel("Net bit rate")
            cap.setStyleSheet("font-size:14px;")
            side.addWidget(cap)
            side.addWidget(self.big)
            side.addWidget(self.txt, 1)
            if tb.snk is not None:
                f = Qt.QFormLayout()
                t = Qt.QDoubleSpinBox(); t.setRange(-41.95, 0); t.setSingleStep(1); t.setValue(a.txgain)
                t.valueChanged.connect(lambda v: tb.snk.set_gain(v))
                f.addRow("Tx gain (dB)", t)
                side.addLayout(f)
            b = Qt.QPushButton("Reset statistics")
            b.clicked.connect(self.clear)
            side.addWidget(b)
            g.addWidget(qw(tb.txspec), 0, 0)
            g.addWidget(qw(tb.rxspec), 0, 1)
            g.addWidget(qw(tb.wfall), 1, 0)
            g.addWidget(qw(tb.const), 1, 1)
            g.addLayout(side, 0, 2, 2, 1)
            for c, s in ((0, 5), (1, 5), (2, 3)):
                g.setColumnStretch(c, s)
            self.busy, self.last, self.worker_err = False, None, ""
            self.t0 = time.time()
            self.marks = deque(maxlen=6)
            self.sens0 = tb.sensors()
            self.log = open(a.log, "w") if a.log else None
            self.clear()
            self.t1 = Qt.QTimer(self); self.t1.timeout.connect(self.snapshot); self.t1.start(100)
            self.t2 = Qt.QTimer(self); self.t2.timeout.connect(self.show_stats); self.t2.start(1000)

        def clear(self):
            self.sum = dict(rx=0, ok=0, bad=0, lost=0, bits=0, err=0)
            self.recent = deque(maxlen=10)
            self.sc = None
            self.sens0 = self.tb.sensors()

        def snapshot(self):
            if self.busy:
                if not conn.poll():
                    return
                r = conn.recv()
                self.busy = False
                self.worker_err = r.get("error", "")
                if not self.worker_err:
                    for k in self.sum:
                        self.sum[k] += r[k]
                    self.last = r
                    if "sc_err" in r and r["rx"]:
                        if self.sc is None:
                            self.sc = dict(err=[], e2=[], rx=[], slot_err=[])
                        for k, v in (("err", r["sc_err"]), ("e2", r["sc_e2"]), ("rx", r["rx"])):
                            self.sc[k].append(v)
                        self.sc["slot_err"] += r["slot_err"]
                    self.recent.append(r)
                    if len(r["points"]) >= 2048:
                        self.tb.pts.set_data([complex(v) for v in r["points"][:16384]])
            if self.tb.rx_samples() < SNAP * SNAP_KEEP:
                return
            # probe_signal_v of GNU Radio 3.10.1 has no lock: a read during an update mixes two pieces, which looked like
            # a gap in the stream. Take the piece only if two reads agree.
            x = np.array(self.tb.probe.level(), np.complex64)
            if not np.array_equal(x, np.array(self.tb.probe.level(), np.complex64)):
                return
            if len(x) == SNAP and x.any():
                self.level = 20 * np.log10(np.sqrt((abs(x) ** 2).mean()) + 1e-12)
                conn.send(x)
                self.busy = True

        def show_stats(self):
            now = time.time()
            self.marks.append((now, self.tb.rx_samples()))
            (ta, na), (tb_, nb) = self.marks[0], self.marks[-1]
            fs = (nb - na) / (tb_ - ta) if tb_ > ta else 0.0
            s = self.sum
            exp = s["rx"] + s["lost"]
            rexp = sum(r["rx"] + r["lost"] for r in self.recent)
            share = sum(r["ok"] for r in self.recent) / rexp if rexp else 0.0
            net = fs / W.unit * W.unit_bits * share
            sens = self.tb.sensors()
            d = dict(t=round(now - self.t0, 1), orx_msps=round(fs / 1e6, 3), net_mbps=round(net / 1e6, 2),
                     gross_mbps=round(fs / W.unit * W.unit_bits / 1e6, 2), pkts_checked=exp, ok=s["ok"], bad=s["bad"], lost=s["lost"],
                     per=(s["bad"] + s["lost"]) / exp if exp else None, loss=s["lost"] / exp if exp else None,
                     ber=s["err"] / s["bits"] if s["bits"] else None,
                     evm_med=round(float(np.median([r["evm"] for r in self.recent if r["evm"] is not None] or [float("nan")])), 2),
                     evm_db=round(self.last["evm"], 2) if self.last and self.last["evm"] is not None else None,
                     orx_dbfs=round(getattr(self, "level", float("nan")), 1), worker_error=self.worker_err)
            if sens and "error" not in sens and self.sens0 and "error" not in self.sens0:
                d.update({k: sens[k] - self.sens0[k] for k in sens})
            elif sens:
                d["sensor_error"] = sens.get("error")
            pc = lambda v: "--" if v is None else "%.3f %%" % (100 * v)
            self.big.setText("%.1f Mb/s" % d["net_mbps"])
            lines = [W.name, "(sampled; only error-free %s count)" % unit, "",
                     "ORx sample rate      %.2f MSPS" % d["orx_msps"],
                     "Raw bit rate         %.1f Mb/s" % d["gross_mbps"],
                     "Raw rate at full speed %.1f Mb/s" % (a.rate / W.unit * W.unit_bits / 1e6), "",
                     "Checked %s   %d" % (unit, exp),
                     "Error-free / with errors  %d / %d" % (s["ok"], s["bad"]),
                     "Lost %s   %d" % (unit, s["lost"]),
                     "Loss rate    " + pc(d["loss"]),
                     "Errors + lost  " + pc(d["per"]),
                     "Bit error rate  " + ("--" if d["ber"] is None else "%.2e" % d["ber"] if s["err"] else "0 (< %.0e)" % (1 / max(1, s["bits"]))),
                     "EVM          " + ("--" if d["evm_db"] is None else "%.1f dB (%.2f %%)" % (d["evm_db"], 100 * 10 ** (d["evm_db"] / 20))),
                     "ORx level    %.1f dBFS" % d["orx_dbfs"], ""]
            if "orx_overflows" in d:
                lines += ["ORx overflows (FPGA) %d" % d["orx_overflows"], "Tx underflows (FPGA) %d" % d["tx_underflows"]]
            elif "sensor_error" in d:
                lines += ["FPGA counters: read failed"]
            if a.sim:
                lines += ["Simulated channel, no board", "SNR %.0f dB" % a.snr if a.snr < 90 else "No noise"]
            if self.worker_err:
                lines += ["Demodulator error: " + self.worker_err[:60]]
            self.txt.setText("\n".join(lines))
            if self.log:
                self.log.write(json.dumps(d) + "\n"); self.log.flush()
            if a.seconds and now - self.t0 > a.seconds:
                if a.shot:
                    self.grab().save(a.shot)
                self.close()

        def closeEvent(self, ev):
            self.t1.stop(); self.t2.stop()
            self.tb.stop(); self.tb.wait()
            if a.log and self.sc:                     # one row per demodulated piece
                np.savez_compressed(a.log + ".npz", err=np.array(self.sc["err"], np.uint16), e2=np.array(self.sc["e2"], np.float32),
                                    rx=self.sc["rx"], slot_err=self.sc["slot_err"])
            try:
                conn.send(None)
            except OSError:
                pass
            worker.join(5)
            ev.accept()

    if a.rt and gr.enable_realtime_scheduling() != gr.RT_OK:
        print("no realtime priority for the flowgraph threads (needs rtprio rights); continuing", flush=True)
    app = Qt.QApplication(sys.argv[:1])
    tb = Flowgraph()
    tb.start()
    w = Window(tb)
    w.show()
    signal.signal(signal.SIGINT, lambda *_: w.close())
    signal.signal(signal.SIGTERM, lambda *_: w.close())
    app.exec_()
    for f in os.listdir(tmp):
        os.remove(os.path.join(tmp, f))
    os.rmdir(tmp)


if __name__ == "__main__":
    main()
