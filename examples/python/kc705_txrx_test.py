#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tx tone -> ORx capture through the KC705 SoapySDR driver (no GNU Radio).

Usage: kc705_txrx_test.py [--rate 61.44e6] [--freq 2.4e9] [--tone 1e6] [--source jesd|loopback]
Prints the strongest ORx bin and the level above the median floor.
"""
import argparse, threading, time
import numpy as np
import SoapySDR
from SoapySDR import SOAPY_SDR_TX, SOAPY_SDR_RX, SOAPY_SDR_CF32

ap = argparse.ArgumentParser()
ap.add_argument("--args", default="driver=kc705,transport=pcie")
ap.add_argument("--rate", type=float, default=61.44e6)
ap.add_argument("--freq", type=float, default=2.4e9)
ap.add_argument("--tone", type=float, default=1e6)
ap.add_argument("--amp", type=float, default=0.3)
ap.add_argument("--txgain", type=float, default=-20)   # = minus attenuation, dB
ap.add_argument("--rxgain", type=float, default=0)
ap.add_argument("--source", default="jesd")
ap.add_argument("--n", type=int, default=1 << 20)
ap.add_argument("--no-tx", action="store_true")
ap.add_argument("--payload", type=int, default=0, help="ORx payload bytes per packet (stream arg payload_bytes)")
a = ap.parse_args()

d = SoapySDR.Device(a.args)
d.writeSetting("orx_source", a.source)
for dr in (SOAPY_SDR_TX, SOAPY_SDR_RX):
    d.setSampleRate(dr, 0, a.rate)
    d.setFrequency(dr, 0, a.freq)
d.setGain(SOAPY_SDR_TX, 0, a.txgain)
d.setGain(SOAPY_SDR_RX, 0, a.rxgain)
print("rate tx/rx", d.getSampleRate(SOAPY_SDR_TX, 0), d.getSampleRate(SOAPY_SDR_RX, 0),
      "freq", d.getFrequency(SOAPY_SDR_RX, 0))

rx = d.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32, [0], {'payload_bytes': str(a.payload)} if a.payload else {})
tx = None if a.no_tx else d.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32, [0])
stop = threading.Event()

def tx_thread():
    blk = 1 << 16
    t = np.arange(blk) / a.rate
    ph = 2 * np.pi * a.tone * t
    # tone period must tile the block: pick blk-multiple periods
    k = round(a.tone * blk / a.rate)
    sig = (a.amp * np.exp(2j * np.pi * k * np.arange(blk) / blk)).astype(np.complex64)
    while not stop.is_set():
        sr = d.writeStream(tx, [sig], blk, timeoutUs=1000000)
        if sr.ret < 0 and sr.ret != -1:  # -1 = timeout
            print("tx err", sr.ret)

if tx is not None:
    d.activateStream(tx)
    th = threading.Thread(target=tx_thread, daemon=True); th.start()
    time.sleep(0.3)
d.activateStream(rx)
buf = np.zeros(1 << 16, np.complex64); out = []; got = 0; ovf = 0; errs = {}
t0 = time.time()
while got < a.n and time.time() - t0 < 20:
    sr = d.readStream(rx, [buf], len(buf), timeoutUs=1000000)
    if sr.ret > 0:
        out.append(buf[:sr.ret].copy()); got += sr.ret
    elif sr.ret == -4:  # overflow
        ovf += 1
    else:
        errs[sr.ret] = errs.get(sr.ret, 0) + 1
stop.set()
d.deactivateStream(rx); d.closeStream(rx)
if tx is not None:
    time.sleep(0.1); d.deactivateStream(tx); d.closeStream(tx)
if not out:
    raise SystemExit(f'no ORx samples; readStream returns {errs}')
x = np.concatenate(out)[: a.n]
nfft = 1 << 16
w = np.hanning(nfft)
segs = x[: len(x) // nfft * nfft].reshape(-1, nfft)
psd = (np.abs(np.fft.fftshift(np.fft.fft(segs * w, axis=1), axes=1)) ** 2).mean(0)
f = np.fft.fftshift(np.fft.fftfreq(nfft, 1 / a.rate))
db = 10 * np.log10(psd + 1e-30)
ex = np.abs(f) > 200e3     # skip the ORx DC offset
p = np.where(ex)[0][db[ex].argmax()]
print(f"time {time.time()-t0:.2f}s  samples {len(x)}  overflows {ovf}  strongest bin outside +-200 kHz {f[p]/1e6:+.4f} MHz  "
      f"{db[p]-np.median(db):.1f} dB above median floor  rms {np.sqrt((abs(x)**2).mean()):.4f}")
