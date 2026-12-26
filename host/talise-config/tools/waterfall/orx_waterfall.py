#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""KC705 ORx live spectrum + waterfall straight from XDMA C2H (no SoapySDR / cfgd needed).

Drains every packet at full rate (245.76 MSPS = 983 MB/s at decim /2) in a reader thread,
and FFTs a few packets per frame for display. Works with the jesd-bringup firmware.

  orx_waterfall.py [--decim 1] [--lo 2400] [--fft 16384] [--fps 25] [--sim]
"""
import argparse, os, signal, struct, subprocess, sys, threading, time
import numpy as np
import pyqtgraph as pg
from pyqtgraph.Qt import QtCore, QtWidgets

ap = argparse.ArgumentParser()
ap.add_argument("--decim", type=int, default=1, help="ORX.DECIM log2: 0=/1 (491.52, too fast for x4), 1=/2 (245.76), 2=/4, 3=/8")
ap.add_argument("--device", default="/dev/xdma0", help="XDMA device prefix")
ap.add_argument("--base", type=float, default=491.52e6, help="ORx profile rate before decimation")
ap.add_argument("--lo", type=float, default=0.0, help="Initial ORx LO in MHz")
ap.add_argument("--follow-lo", action="store_true", help="Read updated ORx LO in integer Hz from stdin")
ap.add_argument("--fft", type=int, default=8192)
ap.add_argument("--avg", type=int, default=4, help="FFTs averaged per displayed line")
ap.add_argument("--fps", type=float, default=25)
ap.add_argument("--rows", type=int, default=400)
ap.add_argument("--pkt", type=int, default=65504)
ap.add_argument("--rt", type=int, default=50, help="SCHED_FIFO priority for the reader thread (0 = off)")
ap.add_argument("--snap", default="", help="save a PNG of the window here every 5 s, and print the status line")
ap.add_argument("--sim", action="store_true", help="synthetic tone + noise, no hardware")
a = ap.parse_args()
if a.fft < 1024 or a.fft > 65536 or a.fft & (a.fft - 1):
    ap.error("--fft must be a power of two from 1024 to 65536")
if min(a.fps, a.base, a.avg, a.rows) <= 0 or a.pkt < 4096 or a.decim not in range(4):
    ap.error("Invalid rate, decimation, FFT average, history size or packet size")
FS = a.base / (1 << a.decim)

st = dict(pkts=0, bytes=0, bad=0, seqerr=0, disc=0, ovf=0, mbps=0.0, rt="off", updated=0.0)
latest = []            # packets handed to the GUI
lock = threading.Lock()
stop = threading.Event()


def set_rt():
    if a.rt <= 0: return
    try:
        os.sched_setscheduler(threading.get_native_id(), os.SCHED_FIFO, os.sched_param(a.rt))
        st["rt"] = f"FIFO {a.rt}"
    except PermissionError:
        st["rt"] = "normal (no rtprio permission)"

def reader_hw():
    # orx_drain (C, SCHED_FIFO) drains every packet at full rate and hands us one packet in `every`.
    every = max(1, int(FS * 4 / a.pkt / (a.fps * a.avg)))
    exe = os.path.join(os.path.dirname(os.path.abspath(__file__)), "orx_drain")
    p = subprocess.Popen([exe, str(a.decim), str(a.pkt), str(every), str(a.rt), a.device], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, bufsize=0)
    st["proc"] = p
    if stop.is_set():
        p.terminate()
    first = p.stderr.readline().decode(errors="replace").strip()
    st["rt"] = first
    if first:
        print(first, flush=True)
    f = p.stdout
    def readn(n):
        out = bytearray()
        while len(out) < n:
            c = f.read(n - len(out))
            if not c: return None
            out += c
        return bytes(out)
    while not stop.is_set():
        hdr = readn(64)
        if hdr is None:
            detail = p.stderr.read().decode(errors="replace").strip()
            st["rt"] = "orx_drain 已退出: " + (detail or first)[-200:]
            print(st["rt"], flush=True)
            break
        pk, se, di, sk, ov, mb, ln, _ = struct.unpack("<8Q", hdr)
        pay = readn(ln)
        if pay is None: break
        if st["pkts"] == 0:
            print("ORx C2H first packet received", flush=True)
        with lock:
            st.update(pkts=pk, seqerr=se, disc=di, bad=sk, ovf=ov, mbps=mb / 1000.0, updated=time.monotonic())
            latest.append(pay)
            del latest[:-64]

def reader_sim():
    set_rt()
    rng = np.random.default_rng(); k = 0; t0 = time.time()
    while not stop.is_set():
        nn = np.arange(k, k + a.pkt // 4); k += a.pkt // 4
        x = 0.3 * np.exp(2j * np.pi * (20e6 + 5e6 * np.sin(time.time())) / FS * nn) + 0.01 * (rng.standard_normal(nn.size) + 1j * rng.standard_normal(nn.size))
        iq = np.empty(2 * nn.size, np.int16); iq[0::2] = x.real * 32767; iq[1::2] = x.imag * 32767
        with lock:
            latest.append(iq.tobytes())
            del latest[:-64]
            st["pkts"] += 1
            st["bytes"] += a.pkt
            st["mbps"] = st["bytes"] / (time.time() - t0) / 1e6
            st["updated"] = time.monotonic()
        time.sleep(0.004)

def fft_window(name, n):
    if name == "Rect":
        return np.ones(n, dtype=np.float32)
    if name == "Hann":
        return np.hanning(n).astype(np.float32)
    phase = 2 * np.pi * np.arange(n) / n
    if name == "Blackman-Harris":
        coefficients = (0.35875, -0.48829, 0.14128, -0.01168)
    else:
        coefficients = (0.21557895, -0.41663158, 0.277263158, -0.083578947, 0.006947368)
    return sum(c * np.cos(k * phase) for k, c in enumerate(coefficients)).astype(np.float32)


class StreamStatus(QtWidgets.QWidget):
    metrics = (
        ("pkts", "Received packets"),
        ("seqerr", "Sequence jumps"),
        ("disc", "Discontinuity flags"),
        ("ovf", "FPGA overflow events"),
        ("bad", "Skipped bytes"),
    )

    def __init__(self):
        super().__init__()
        self.previous = None
        self.dialog = None
        self.values = {}
        row = QtWidgets.QHBoxLayout(self)
        row.setContentsMargins(0, 0, 0, 0)
        self.throughput = QtWidgets.QLabel()
        self.health = QtWidgets.QLabel()
        self.health.setToolTip("Rates are measured over the latest update interval. Sequence jumps count events, not missing packets.")
        self.freeze_state = QtWidgets.QLabel()
        button = QtWidgets.QPushButton("Stream statistics…")
        button.clicked.connect(self.show_details)
        row.addWidget(self.throughput)
        row.addSpacing(12)
        row.addWidget(self.health)
        row.addStretch()
        row.addWidget(self.freeze_state)
        row.addWidget(button)
        self.timer = QtCore.QTimer(self)
        self.timer.timeout.connect(self.refresh)
        self.timer.start(1000)
        self.refresh()

    @staticmethod
    def compact_rate(rate):
        for scale, suffix in ((1e9, "G"), (1e6, "M"), (1e3, "k")):
            if rate >= scale:
                return f"{rate / scale:.1f}{suffix}/s"
        return f"{rate:.1f}/s"

    def show_details(self):
        if self.dialog is None:
            self.dialog = QtWidgets.QDialog(self)
            self.dialog.setWindowTitle("ORx C2H stream statistics")
            form = QtWidgets.QFormLayout(self.dialog)
            form.addRow(QtWidgets.QLabel("Totals since opening this viewer · rate over the latest interval"))
            for key, label in self.metrics:
                self.values[key] = QtWidgets.QLabel()
                form.addRow(label, self.values[key])
            self.reader = QtWidgets.QLabel()
            self.reader.setWordWrap(True)
            form.addRow("Reader", self.reader)
            form.addRow(QtWidgets.QLabel("A sequence jump is one observed gap or reorder, not a missing-packet count."))
            self.dialog.resize(510, self.dialog.sizeHint().height())
            self.render_details()
        self.dialog.show()
        self.dialog.raise_()

    def render_details(self):
        if self.dialog is None:
            return
        for key, _ in self.metrics:
            total = self.totals[key]
            rate = self.rates.get(key)
            self.values[key].setText(f"{total:,}" if rate is None else f"{total:,}  ·  {rate:,.1f}/s")
        self.reader.setText(self.totals["rt"])

    def refresh(self):
        now = time.monotonic()
        with lock:
            self.totals = st.copy()
        live = bool(self.totals["updated"]) and now - self.totals["updated"] < 2.5
        self.rates = {}
        if live and self.previous and self.previous[1]["updated"]:
            elapsed = max(now - self.previous[0], 0.001)
            for key, _ in self.metrics:
                self.rates[key] = max(0, self.totals[key] - self.previous[1][key]) / elapsed
        self.previous = (now, self.totals)
        speed = f"{self.totals['mbps']:.1f} MB/s" if live else "— MB/s"
        self.throughput.setText(f"{'Simulated' if a.sim else 'PCIe C2H'}  ·  {speed}")
        warnings = [
            (key, label) for key, label in (("seqerr", "seq"), ("disc", "discont."), ("ovf", "overflow"), ("bad", "skipped B"))
            if self.rates.get(key, 0)
        ]
        if not live:
            self.health.setText("Waiting for data" if not self.totals["pkts"] else "No recent data")
        elif warnings:
            self.health.setText("Recent  ·  " + "  ·  ".join(
                f"{label} {self.compact_rate(self.rates[key])}" for key, label in warnings))
        else:
            self.health.setText("No recent errors" if self.rates else "Receiving")
        self.health.setStyleSheet("font-weight: 600;" if warnings or not live else "")
        self.render_details()

    def text(self):
        return "  ·  ".join((self.throughput.text(), self.health.text()))

    def set_frozen(self, frozen):
        self.freeze_state.setText("Display frozen" if frozen else "")


class WaterfallWindow(QtWidgets.QWidget):
    def __init__(self):
        super().__init__()
        self.lo_hz = round(a.lo * 1e6)
        self.average_power = None
        self.max_db = None

        layout = QtWidgets.QVBoxLayout(self)
        toolbar = QtWidgets.QHBoxLayout()
        toolbar.addWidget(QtWidgets.QLabel("View"))
        self.mode = QtWidgets.QComboBox()
        self.mode.addItems(["Spectrum + waterfall", "Spectrum", "Time (I/Q)"])
        toolbar.addWidget(self.mode)
        self.freeze = QtWidgets.QCheckBox("Freeze display")
        self.freeze.setToolTip("Hold the display while C2H keeps draining.")
        toolbar.addWidget(self.freeze)
        clear = QtWidgets.QPushButton("Clear history")
        reset_zoom = QtWidgets.QPushButton("Reset zoom")
        png = QtWidgets.QPushButton("PNG…")
        for button in (clear, reset_zoom, png):
            toolbar.addWidget(button)
        toolbar.addStretch()
        self.lo_label = QtWidgets.QLabel()
        toolbar.addWidget(self.lo_label)
        layout.addLayout(toolbar)

        body = QtWidgets.QHBoxLayout()
        plots = QtWidgets.QVBoxLayout()
        body.addLayout(plots, 1)
        layout.addLayout(body, 1)
        self.spec = pg.PlotWidget()
        self.spec.setLabel("bottom", "Frequency", units="MHz")
        self.spec.getAxis("bottom").enableAutoSIPrefix(False)
        self.spec.setLabel("left", "Level", units="dBFS")
        self.spec.showGrid(x=True, y=True, alpha=0.3)
        self.trace = self.spec.plot(pen="y")
        self.hold_trace = self.spec.plot(pen=pg.mkPen("#4fc3f7"))
        self.hold_trace.hide()
        plots.addWidget(self.spec, 3)

        self.waterfall = pg.PlotWidget()
        self.waterfall.setLabel("bottom", "Frequency", units="MHz")
        self.waterfall.getAxis("bottom").enableAutoSIPrefix(False)
        self.waterfall.setLabel("left", "History (frames)")
        self.waterfall.setXLink(self.spec)
        self.waterfall.setMouseEnabled(x=True, y=False)
        self.image = pg.ImageItem(axisOrder="col-major")
        self.image.setLookupTable(pg.colormap.get("viridis").getLookupTable())
        self.waterfall.addItem(self.image)
        self.waterfall.setYRange(0, a.rows, padding=0)
        self.waterfall.disableAutoRange()
        plots.addWidget(self.waterfall, 2)

        self.iq = pg.PlotWidget()
        self.iq.setLabel("bottom", "Time", units="µs")
        self.iq.getAxis("bottom").enableAutoSIPrefix(False)
        self.iq.setLabel("left", "Amplitude (FS)")
        self.iq.showGrid(x=True, y=True, alpha=0.3)
        self.iq.addLegend()
        self.i_trace = self.iq.plot(pen="y", name="I")
        self.q_trace = self.iq.plot(pen="#4fc3f7", name="Q")
        plots.addWidget(self.iq)
        self.iq.hide()

        settings = QtWidgets.QGroupBox("FFT / Display")
        form = QtWidgets.QFormLayout(settings)
        self.fft = QtWidgets.QComboBox()
        self.fft.addItems([str(2**p) for p in range(10, 17)])
        self.fft.setCurrentText(str(a.fft))
        self.window = QtWidgets.QComboBox()
        self.window.addItems(["Rect", "Hann", "Blackman-Harris", "Flat Top"])
        self.window.setCurrentText("Blackman-Harris")
        self.average = self.spin(1, 128, a.avg)
        self.max_hold = QtWidgets.QCheckBox()
        self.ref = self.spin(-180, 30, 0, " dBFS")
        self.span = self.spin(5, 200, 140, " dB")
        self.color_floor = self.spin(-200, 29, -130, " dBFS")
        self.color_ceiling = self.spin(-199, 30, -30, " dBFS")
        for label, field in (
            ("FFT size", self.fft), ("Window", self.window), ("Average (frames)", self.average),
            ("Max hold", self.max_hold), ("Reference", self.ref), ("Display range", self.span),
            ("Waterfall floor", self.color_floor), ("Waterfall ceiling", self.color_ceiling),
        ):
            form.addRow(label, field)
        side = QtWidgets.QVBoxLayout()
        side.addWidget(settings)
        side.addStretch()
        body.addLayout(side)
        self.status = StreamStatus()
        layout.addWidget(self.status)

        self.fft.currentTextChanged.connect(self.configure_fft)
        self.window.currentTextChanged.connect(self.configure_fft)
        self.average.valueChanged.connect(self.reset_average)
        self.max_hold.toggled.connect(self.toggle_hold)
        self.ref.valueChanged.connect(self.apply_levels)
        self.span.valueChanged.connect(self.apply_levels)
        self.color_floor.valueChanged.connect(self.apply_levels)
        self.color_ceiling.valueChanged.connect(self.apply_levels)
        self.mode.currentIndexChanged.connect(self.set_view)
        self.freeze.toggled.connect(self.discard_pending)
        self.freeze.toggled.connect(self.status.set_frozen)
        clear.clicked.connect(self.clear_history)
        reset_zoom.clicked.connect(self.reset_zoom)
        png.clicked.connect(self.save_png)
        self.configure_fft()
        self.reset_zoom()
        self.apply_levels()
        self.resize(1400, 900)

    @staticmethod
    def spin(lo, hi, value, suffix=""):
        spin = QtWidgets.QSpinBox()
        spin.setRange(lo, hi)
        spin.setValue(value)
        spin.setSuffix(suffix)
        return spin

    def reset_zoom(self):
        center = self.lo_hz / 1e6
        self.spec.setXRange(center - FS / 2e6, center + FS / 2e6, padding=0)
        self.iq.setXRange(0, 128e6 / FS, padding=0)
        self.iq.setYRange(-1, 1, padding=0)

    def set_view(self, mode):
        self.spec.setVisible(mode != 2)
        self.waterfall.setVisible(mode == 0)
        self.iq.setVisible(mode == 2)

    def apply_levels(self):
        self.spec.setYRange(self.ref.value() - self.span.value(), self.ref.value(), padding=0)
        low, high = self.color_floor.value(), self.color_ceiling.value()
        if low >= high:
            self.color_floor.blockSignals(True)
            self.color_floor.setValue(high - 1)
            self.color_floor.blockSignals(False)
            low = high - 1
        self.image.setLevels((low, high))

    def toggle_hold(self, enabled):
        self.max_db = None
        self.hold_trace.clear()
        self.hold_trace.setVisible(enabled)

    def reset_average(self):
        self.average_power = None

    def discard_pending(self):
        with lock:
            latest.clear()

    def update_axis(self):
        center = self.lo_hz / 1e6
        self.f = self.base_freq + center
        self.lo_label.setText(f"ORx LO  {center:.6f} MHz   ·   {FS/1e6:.2f} MSPS")
        self.setWindowTitle(f"KC705 ORx 瀑布图 · {center:.6f} MHz")
        # Image pixels represent frequency bins, with the first pixel centered on the first bin.
        bin_width = FS / 1e6 / self.nfft
        self.image.setRect(QtCore.QRectF(center - FS / 2e6 - bin_width / 2, 0, FS / 1e6, a.rows))

    def set_lo(self, hz):
        if hz <= 0 or hz == self.lo_hz:
            return
        delta = (hz - self.lo_hz) / 1e6
        left, right = self.spec.viewRange()[0]
        self.lo_hz = hz
        # History and peak hold acquired at a different tuning must not be re-labeled.
        self.clear_history()
        self.update_axis()
        self.spec.setXRange(left + delta, right + delta, padding=0)
        print(f"ORx axis centered at {hz} Hz", flush=True)

    def configure_fft(self):
        self.nfft = int(self.fft.currentText())
        self.coefficients = fft_window(self.window.currentText(), self.nfft)
        self.coherent_gain = float(self.coefficients.sum()) ** 2
        self.base_freq = np.fft.fftshift(np.fft.fftfreq(self.nfft, 1 / FS)) / 1e6
        self.columns = min(self.nfft, 2048)
        self.clear_history()
        self.update_axis()

    def clear_history(self):
        self.discard_pending()
        self.reset_average()
        self.max_db = None
        self.trace.clear()
        self.hold_trace.clear()
        self.i_trace.clear()
        self.q_trace.clear()
        self.history = np.full((self.columns, a.rows), -180, dtype=np.float32)
        self.image.setImage(self.history, autoLevels=False)

    def save_png(self):
        path, _ = QtWidgets.QFileDialog.getSaveFileName(self, "Save ORx display", "orx.png", "PNG image (*.png)")
        if path and not self.grab().save(path):
            QtWidgets.QMessageBox.warning(self, "Save ORx display", "Could not write the PNG file.")

    def tick(self):
        with lock:
            packets = latest[:]
            latest.clear()
        if packets and not self.freeze.isChecked():
            # The fast reader forwards decimated packets. Never join separate
            # hardware packets into one FFT as their I/Q is not contiguous.
            raw = np.frombuffer(packets[-1], "<i2")
            shown = min(512, raw.size // 2)
            us = np.arange(shown) * 1e6 / FS
            self.i_trace.setData(us, raw[:2 * shown:2] / 32768.0)
            self.q_trace.setData(us, raw[1:2 * shown:2] / 32768.0)
            segments = []
            for payload in packets[-4:]:
                count = len(payload) // (4 * self.nfft)
                if count:
                    segments.append(np.frombuffer(payload, "<i2", count=count * 2 * self.nfft))
            if segments and self.mode.currentIndex() != 2:
                raw = np.concatenate(segments)
                iq = (raw.astype(np.float32) / 32768.0).view(np.complex64).reshape(-1, self.nfft)
                power = (np.abs(np.fft.fft(iq * self.coefficients, axis=1)) ** 2).mean(axis=0) / self.coherent_gain
                if self.average_power is None:
                    self.average_power = power
                else:
                    self.average_power += (power - self.average_power) / self.average.value()
                db = np.fft.fftshift(10 * np.log10(self.average_power + 1e-20))
                self.trace.setData(self.f, db)
                if self.max_hold.isChecked():
                    self.max_db = db if self.max_db is None else np.maximum(self.max_db, db)
                    self.hold_trace.setData(self.f, self.max_db)
                self.history = np.roll(self.history, -1, axis=1)
                self.history[:, -1] = db.reshape(self.columns, -1).max(axis=1)
                self.image.setImage(self.history, autoLevels=False)


app = pg.mkQApp("KC705 ORx")
w = WaterfallWindow()
# One forwarded packet has to hold a full FFT. The current image is configured
# for 65504-byte packets, so disable larger choices without changing hardware.
for index in range(w.fft.count()):
    if int(w.fft.itemText(index)) * 4 > a.pkt:
        w.fft.model().item(index).setEnabled(False)
if a.fft * 4 > a.pkt:
    highest = max(index for index in range(w.fft.count()) if w.fft.model().item(index).isEnabled())
    w.fft.setCurrentIndex(highest)
w.fft.setToolTip("FFT sizes are limited to one contiguous C2H packet.")
w.show()

if a.follow_lo:
    stdin_fd = sys.stdin.fileno()
    os.set_blocking(stdin_fd, False)
    notifier = QtCore.QSocketNotifier(stdin_fd, QtCore.QSocketNotifier.Type.Read)
    buffer = bytearray()

    def receive_lo(*_):
        try:
            data = os.read(stdin_fd, 4096)
        except BlockingIOError:
            return
        if not data:
            notifier.setEnabled(False)
            return
        buffer.extend(data)
        while b"\n" in buffer:
            line, _, rest = buffer.partition(b"\n")
            buffer[:] = rest
            if line.isdigit():
                w.set_lo(int(line))

    notifier.activated.connect(receive_lo)

threading.Thread(target=reader_sim if a.sim else reader_hw, daemon=True).start()
tm = QtCore.QTimer()
tm.timeout.connect(w.tick)
tm.start(max(1, int(1000 / a.fps)))
if a.snap:
    def snap():
        w.grab().save(a.snap)
        print(time.strftime("%H:%M:%S"), w.status.text(), flush=True)

    ts = QtCore.QTimer()
    ts.timeout.connect(snap)
    ts.start(5000)

def _quit():
    stop.set()
    p = st.get("proc")
    if p and p.poll() is None:
        p.terminate()
        try:
            p.wait(timeout=4)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()

app.aboutToQuit.connect(_quit)
signal.signal(signal.SIGTERM, lambda *_: app.quit()); signal.signal(signal.SIGINT, lambda *_: app.quit())
_keep = QtCore.QTimer(); _keep.timeout.connect(lambda: None); _keep.start(200)   # let Python see signals
app.exec_() if hasattr(app, "exec_") else app.exec()
