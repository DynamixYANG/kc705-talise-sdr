#!/usr/bin/env python3
"""Tx only through Soapy (CF32, 64K-sample writes of a repeating tone), FPGA tx_underflows sensor before/after."""
import sys, time, numpy as np, SoapySDR
from SoapySDR import *
rate = float(sys.argv[1]); secs = float(sys.argv[2]); gain = float(sys.argv[3]) if len(sys.argv) > 3 else -10
d = SoapySDR.Device("driver=kc7x5,transport=pcie")
d.setSampleRate(SOAPY_SDR_TX, 0, rate); d.setFrequency(SOAPY_SDR_TX, 0, 2.4e9); d.setGain(SOAPY_SDR_TX, 0, gain)
tx = d.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32, [0]); d.activateStream(tx)
blk = 1 << 16; k = round(1e6 * blk / rate)
sig = (0.5 * np.exp(2j * np.pi * k * np.arange(blk) / blk)).astype(np.complex64)
u0 = d.readSensor("tx_underflows"); n = 0; errs = {}; t0 = time.time()
while time.time() - t0 < secs:
    sr = d.writeStream(tx, [sig], blk, timeoutUs=1000000)
    if sr.ret > 0: n += sr.ret
    elif sr.ret != -1: errs[sr.ret] = errs.get(sr.ret, 0) + 1
dt = time.time() - t0
d.deactivateStream(tx); d.closeStream(tx)
print(f"RESULT tx-only rate={rate/1e6} dur={dt:.2f}s samples={n} avg={n/dt/1e6:.2f} MS/s errs={errs} tx_underflows {u0} -> {d.readSensor('tx_underflows')}")
