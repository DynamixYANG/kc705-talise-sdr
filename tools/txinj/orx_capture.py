#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Play a generated waveform from DDR3 in a loop and take ORx ADC burst captures (ORX.SRC = 0): one with the
playback stopped, one while it plays. Prints channel power against the floor and how well the capture matches the
played file, and draws the two spectra. PCIe only. The playback is left running unless --stop is given.

  orx_capture.py ~/work/tx-inj-waveforms/nr100_tm31a_256qam_fdd.cf32 --atten 10 --out DIR
"""
import argparse
import json
import os
import sys
import time

import numpy as np
from scipy import signal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import loopback_check as lc  # noqa: E402

FS_DAC = 491.52e6
N = 1 << 22


def capture(dev, c2h, play):
    """N ORx samples; with play=True the loop playback is (re)started and captured from its start"""
    dev.write("BURST.CTRL", 2)
    time.sleep(0.05)
    dev.write("ORX.CTRL", 0)
    dev.write("ORX.SRC", 0)
    dev.write("ORX.DECIM", 0)
    if play:
        lc.arm(dev, 8, N, 1)
    else:
        dev.write("ORX.CHAN_MASK", 1)
        dev.write("ORX.FORMAT", 0)
        dev.write("BURST.ORX_BASE", dev.read("BURST.DDR_SIZE") // 2)
        dev.write("BURST.ORX_LEN", 4 * N)
        dev.write("BURST.MODE", 0b110)
        dev.write("BURST.CTRL", 1)
    lc.wait(lambda: dev.read("BURST.STATUS") & 4, 5, "capture, status 0x%x" % dev.read("BURST.STATUS"))
    raw = np.frombuffer(lc.cfg_readback(dev, c2h, 4 * N), np.int16).astype(float)
    dev.write("BURST.CTRL", 2)
    return (raw[0::2] + 1j * raw[1::2]) / 32768


def psd(x, fs):
    f, p = signal.welch(x, fs, window="blackmanharris", nperseg=8192, return_onesided=False, detrend=False)
    return np.fft.fftshift(f), np.fft.fftshift(p)


def band_db(f, p, lo, hi):
    s = (f >= lo) & (f < hi) & (np.abs(f) > 200e3)     # leave out the LO leakage / DC spike
    return float(10 * np.log10(np.sum(p[s]) * (f[1] - f[0]) + 1e-30))


def match(y, ref, taps=64):
    """delay of ref in y, then a short FIR fit ref -> y; returns delay, fraction of y explained, residual dB"""
    n = 1 << 21
    seg = y[1 << 18: (1 << 18) + n]
    r = np.resize(ref, max(len(ref), n))
    xc = np.fft.ifft(np.fft.fft(seg, len(r)) * np.conj(np.fft.fft(r)))
    lag = int(np.argmax(np.abs(xc)))                   # seg[k] ~ r[k - lag]
    peak = float(np.abs(xc[lag]) / np.median(np.abs(xc)))
    a = np.stack([np.resize(np.roll(r, lag + d - taps // 2), n)[:1 << 17] for d in range(taps)], axis=1)
    h = np.linalg.lstsq(a.astype(complex), seg[:1 << 17], rcond=1e-3)[0]   # oversampled: regularise
    full = sum(h[d] * np.resize(np.roll(r, lag + d - taps // 2), n) for d in range(taps))
    err = seg - full
    return lag, peak, float(10 * np.log10(np.sum(np.abs(err) ** 2) / np.sum(np.abs(seg) ** 2)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file")
    ap.add_argument("--atten", type=float, default=10.0, help="Tx1 attenuation in dB")
    ap.add_argument("--bw", type=float, default=98.28e6, help="occupied bandwidth of the signal")
    ap.add_argument("--out", default=".")
    ap.add_argument("--stop", action="store_true", help="stop the playback at the end")
    args = ap.parse_args()
    meta = json.load(open(os.path.splitext(args.file)[0] + ".json"))
    fs = meta["sample_rate"]
    log2 = int(round(np.log2(FS_DAC / fs)))
    assert meta.get("channels", 1) == 1 and 0 <= log2 <= 3 and abs(FS_DAC / 2 ** log2 - fs) < 1
    x = np.fromfile(args.file, np.complex64)

    dev = lc.Device.open(pcie="/dev/xdma0")
    c2h = os.open("/dev/xdma0_c2h_1", os.O_RDONLY)
    fs_rx = dev.read("SYS.SAMPLE_RATE") or FS_DAC
    os.makedirs(args.out, exist_ok=True)
    dev.rpc.call("SET_TX_ATTEN", [0, int(round(args.atten * 1000))])
    res = dict(file=os.path.basename(args.file), orx_msps=fs_rx / 1e6,
               tx1_atten_db=dev.rpc.call("GET_TX_ATTEN", [0])[1][0] / 1000.0)

    dev.write("BURST.CTRL", 2)
    time.sleep(0.05)
    dev.write("ORX.CTRL", 0)
    dev.write("TX.INTERP", log2)
    dev.burst_load(lc.to_iq16(x).tobytes(), 1)
    dev.write("BURST.TX_BASE", 0)
    dev.write("BURST.TX_LEN", 4 * len(x))

    off = capture(dev, c2h, False)
    on = capture(dev, c2h, True)
    res["engine_errors"] = dev.read("BURST.ERR_COUNT")

    half = args.bw / 2
    f, p_on = psd(on[1 << 18:], fs_rx)
    _, p_off = psd(off, fs_rx)
    res["channel_dbfs_on"] = round(band_db(f, p_on, -half, half), 1)
    res["channel_dbfs_off"] = round(band_db(f, p_off, -half, half), 1)
    res["adjacent_dbfs_on"] = [round(band_db(f, p_on, c - half, c + half), 1) for c in (-100e6, 100e6)]
    res["peak_dbfs_on"] = round(float(20 * np.log10(np.max(np.abs(on)) + 1e-12)), 1)
    up = int(round(fs_rx / fs))
    ref = signal.resample_poly(np.concatenate([x[-64:], x, x[:64]]), up, 1)[64 * up:-64 * up] if up > 1 else x
    ref_bins = np.abs(np.fft.fftfreq(len(on), 1 / fs_rx))
    spec = np.fft.fft(on)                              # compare the occupied channel only, without DC
    spec[(ref_bins > half + 0.3e6) | (ref_bins < 100e3)] = 0
    lag, peak, resid = match(np.fft.ifft(spec), ref)
    res.update(delay_samples=lag, correlation_peak_over_median=round(peak, 1), fit_residual_db=round(resid, 1))

    lc.arm(dev, 0, 0, 1)                               # leave it looping
    time.sleep(0.2)
    res["loop_running"] = bool(dev.read("BURST.STATUS") & 2)
    if args.stop:
        dev.write("BURST.CTRL", 2)
    os.close(c2h)

    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    name = os.path.splitext(os.path.basename(args.file))[0]
    plt.figure(figsize=(12, 5), dpi=130)
    plt.plot(f / 1e6, 10 * np.log10(p_on + 1e-30), lw=0.8, label="playing %s, Tx1 atten %g dB" % (name, args.atten))
    plt.plot(f / 1e6, 10 * np.log10(p_off + 1e-30), lw=0.8, label="playback stopped")
    plt.xlabel("offset from LO, MHz")
    plt.ylabel("ORx PSD, dBFS/Hz")
    plt.grid(alpha=0.3)
    plt.legend()
    plt.title("ORx ADC burst capture, %g MSPS, %d samples" % (fs_rx / 1e6, N))
    plt.tight_layout()
    plt.savefig(os.path.join(args.out, name + "_orx.png"))
    np.save(os.path.join(args.out, name + "_orx.npy"), on[:1 << 20].astype(np.complex64))
    json.dump(res, open(os.path.join(args.out, name + "_orx.json"), "w"), indent=1)
    print(json.dumps(res, indent=1))


if __name__ == "__main__":
    main()
