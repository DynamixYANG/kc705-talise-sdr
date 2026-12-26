#!/usr/bin/env python3
"""ORx only (no Tx stream), 122.88 MSPS, 2.4 GHz: record N contiguous pieces of 262144 samples spaced over ~10 s, compare spectra."""
import sys, time, numpy as np, SoapySDR
from SoapySDR import *
rate = 122.88e6; N = 262144; npieces = 20; span = 10.0
d = SoapySDR.Device("driver=kc7x5,transport=pcie")
d.setSampleRate(SOAPY_SDR_RX, 0, rate); d.setFrequency(SOAPY_SDR_RX, 0, float(sys.argv[2])); d.setAntenna(SOAPY_SDR_RX, 0, "ORX1")
print("Soapy getGain(RX) =", d.getGain(SOAPY_SDR_RX, 0), "dB (not set by this script)", flush=True)
rx = d.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32, [0]); d.activateStream(rx)
buf = np.zeros(1 << 16, np.complex64); pieces = []; t0 = time.time(); nxt = t0 + 1.0; cur = None; ovf = 0
while len(pieces) < npieces:
    sr = d.readStream(rx, [buf], len(buf), timeoutUs=1000000)
    if sr.ret == -4: ovf += 1; cur = None; continue
    if sr.ret <= 0: continue
    if cur is None and time.time() >= nxt:
        cur = []; nxt += span / npieces
    if cur is not None:
        cur.append(buf[:sr.ret].copy())
        if sum(len(c) for c in cur) >= N:
            pieces.append(np.concatenate(cur)[:N]); cur = None
print("overflow returns during capture:", ovf, " capture took %.1f s" % (time.time() - t0), flush=True)
d.deactivateStream(rx); d.closeStream(rx)
np.save(sys.argv[1] + ".npy", np.array(pieces))
