#!/usr/bin/env python3
"""ORx (and optional Tx tone) through the KC705 Soapy module for N seconds; counts samples vs real time and overflow returns."""
import argparse, threading, time
import numpy as np
import SoapySDR
from SoapySDR import *
ap = argparse.ArgumentParser()
ap.add_argument("--args", default="driver=kc7x5,transport=pcie")
ap.add_argument("--rate", type=float, default=122.88e6)
ap.add_argument("--freq", type=float, default=2.4e9)
ap.add_argument("--secs", type=float, default=60)
ap.add_argument("--tx", action="store_true")
ap.add_argument("--txgain", type=float, default=-10)
ap.add_argument("--tone", type=float, default=1e6)
ap.add_argument("--amp", type=float, default=0.5)
a = ap.parse_args()
d = SoapySDR.Device(a.args)
for dr in ((SOAPY_SDR_TX,) if a.tx else ()) + (SOAPY_SDR_RX,):
    d.setSampleRate(dr, 0, a.rate); d.setFrequency(dr, 0, a.freq)
if a.tx: d.setGain(SOAPY_SDR_TX, 0, a.txgain)
d.setGain(SOAPY_SDR_RX, 0, 0); d.setAntenna(SOAPY_SDR_RX, 0, "ORX1")
rx = d.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32, [0])
stop = threading.Event(); txs = dict(n=0, err={})
if a.tx:
    tx = d.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32, [0]); d.activateStream(tx)
    def txt():
        blk = 1 << 16; k = round(a.tone * blk / a.rate)
        sig = (a.amp * np.exp(2j * np.pi * k * np.arange(blk) / blk)).astype(np.complex64)
        while not stop.is_set():
            sr = d.writeStream(tx, [sig], blk, timeoutUs=1000000)
            if sr.ret > 0: txs["n"] += sr.ret
            elif sr.ret != -1: txs["err"][sr.ret] = txs["err"].get(sr.ret, 0) + 1
    th = threading.Thread(target=txt, daemon=True); th.start(); time.sleep(0.3)
s0=(d.readSensor('orx_overflows'),d.readSensor('tx_underflows'))
_ta=time.time(); d.activateStream(rx); print("activateStream(rx) took %.2f s; tx samples written before it returned: %d" % (time.time()-_ta, txs["n"]), flush=True)
buf = np.zeros(1 << 16, np.complex64)
got = ovf = 0; errs = {}; keep = []; t0 = time.time(); nxt = t0 + 10; lg = 0
while time.time() - t0 < a.secs:
    sr = d.readStream(rx, [buf], len(buf), timeoutUs=1000000)
    if sr.ret > 0:
        got += sr.ret
        if len(keep) < 64: keep.append(buf[:sr.ret].copy())
    elif sr.ret == -4: ovf += 1
    else: errs[sr.ret] = errs.get(sr.ret, 0) + 1
    if time.time() >= nxt:
        print(f"t={time.time()-t0:5.1f}s rx={got/1e6:9.1f} MS ovf={ovf} errs={errs} last10s={(got-lg)/10e6:.2f} MS/s", flush=True); lg = got; nxt += 10
dt = time.time() - t0; stop.set()
d.deactivateStream(rx); d.closeStream(rx)
if a.tx: th.join(2); d.deactivateStream(tx); d.closeStream(tx)
print('FPGA orx_overflows',s0[0],'->',d.readSensor('orx_overflows'),' tx_underflows',s0[1],'->',d.readSensor('tx_underflows'))
exp = a.rate * dt
print(f"RESULT rate={a.rate/1e6} tx={a.tx} dur={dt:.2f}s samples={got} expected={exp:.0f} ratio={got/exp:.5f} avg={got/dt/1e6:.3f} MS/s overflows={ovf} other_errs={errs} tx_samples={txs['n']} tx_errs={txs['err']}")
if keep:
    x = np.concatenate(keep); n = 1 << 15; seg = x[:len(x)//n*n].reshape(-1, n)
    db = 10*np.log10((abs(np.fft.fftshift(np.fft.fft(seg*np.hanning(n), axis=1), axes=1))**2).mean(0)+1e-30)
    f = np.fft.fftshift(np.fft.fftfreq(n, 1/a.rate)); ex = abs(f) > 200e3; p = np.where(ex)[0][db[ex].argmax()]
    print(f"spectrum: strongest bin outside +-200 kHz {f[p]/1e6:+.4f} MHz, {db[p]-np.median(db):.1f} dB above median; rms {np.sqrt((abs(x)**2).mean()):.4f}")
