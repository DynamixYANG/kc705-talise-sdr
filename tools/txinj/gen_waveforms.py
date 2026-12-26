#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Test waveforms for the KC705 Tx Injection (DDR3 playback) path.

The DAC side runs at 491.52 MSPS. A file may be at 491.52 / 1, 2, 4 or 8 MSPS; the FPGA interpolates it
(TX.INTERP), so every waveform is made at one of those rates. Files are cf32 (I, Q float32, full scale 1.0)
with a .json sidecar that talise-config reads for the sample rate. Every file is one period of a waveform that
repeats without a step, and its length is a multiple of 16 samples (64-byte DDR3 bursts).

These are test stimuli, not conformance signals: the NR files follow the test-model grid (bandwidth, SCS,
modulation, TDD pattern) without control channels, SSB or coding; the WCDMA file is TM1-like (real spreading
and scrambling, random data); the Wi-Fi file has the 160 MHz EHT tone plan and 4096-QAM without coding.

    python3 gen_waveforms.py OUTDIR [--only name,name]
"""
import argparse
import json
import os

import numpy as np
from scipy import signal

FS_DAC = 491.52e6
PEAK = 10 ** (-1 / 20)                       # -1 dBFS peak for the modulated signals
RNG = np.random.default_rng(705)


def norm_peak(x, peak=PEAK):
    return x * (peak / np.max(np.abs(x)))


def qam(n, bits):
    """n random points of a square 2^bits QAM with unit mean power"""
    m = 1 << (bits // 2)
    a = 2 * RNG.integers(0, m, n) - (m - 1)
    b = 2 * RNG.integers(0, m, n) - (m - 1)
    return (a + 1j * b) / np.sqrt(2 * (m * m - 1) / 3)


# ------------------------------------------------------------------ CW

def cw(tones_hz, dbfs, fs=FS_DAC, dur=1e-3):
    n = int(round(fs * dur))
    t = np.arange(n) / fs
    amp = 10 ** (dbfs / 20)
    return sum(amp * np.exp(2j * np.pi * f * t) for f in tones_hz).astype(np.complex64)


def tdd_gate(x, period, on):
    """zero the samples of each period after the first `on` samples"""
    y = x.copy()
    for k in range(0, len(x), period):
        y[k + on:k + period] = 0
    return y


# ------------------------------------------------------------------ WCDMA

def scrambling_code(n_code=0, n=38400):
    """25.213 downlink complex scrambling code"""
    L = (1 << 18) - 1
    x = np.zeros(L, np.uint8)
    y = np.zeros(L, np.uint8)
    x[0] = 1
    y[:18] = 1
    for i in range(L - 18):
        x[i + 18] = x[i + 7] ^ x[i]
        y[i + 18] = y[i + 10] ^ y[i + 7] ^ y[i + 5] ^ y[i]
    i = np.arange(n)
    z = x[(i + n_code) % L] ^ y[i]
    zq = x[(i + 131072 + n_code) % L] ^ y[(i + 131072) % L]
    return (1 - 2.0 * z) + 1j * (1 - 2.0 * zq)


def ovsf(sf, k):
    h = np.array([[1]])
    while h.shape[0] < sf:
        n = h.shape[0]
        nxt = np.empty((2 * n, 2 * n))
        for r in range(n):
            nxt[2 * r] = np.concatenate([h[r], h[r]])
            nxt[2 * r + 1] = np.concatenate([h[r], -h[r]])
        h = nxt
    return h[k]


def wcdma_tm1(n_dpch=64, sps=16):
    chips = 38400                              # one 10 ms frame at 3.84 Mcps
    total = np.zeros(chips, complex)

    def channel(sf, code, power_db, bits):
        nsym = chips // sf
        d = qam(nsym, 2) if bits is None else bits
        return 10 ** (power_db / 20) * np.repeat(d, sf) * np.tile(ovsf(sf, code), nsym)

    total += channel(256, 0, -10, np.full(150, (1 + 1j) / np.sqrt(2)))      # P-CPICH
    total += channel(256, 1, -10, None)                                     # P-CCPCH
    total += channel(256, 3, -18, None)                                     # PICH
    codes = RNG.choice(np.arange(2, 128), n_dpch, replace=False)
    for c in codes:
        total += channel(128, int(c), -16 - RNG.uniform(0, 10), None)
    total *= scrambling_code(0, chips)

    a, span = 0.22, 8                          # RRC, applied circularly (periodic frame)
    t = np.arange(-span * sps, span * sps + 1) / sps
    with np.errstate(divide="ignore", invalid="ignore"):
        h = (np.sin(np.pi * t * (1 - a)) + 4 * a * t * np.cos(np.pi * t * (1 + a))) / (np.pi * t * (1 - (4 * a * t) ** 2))
    h[t == 0] = 1 - a + 4 * a / np.pi
    edge = np.isclose(np.abs(t), 1 / (4 * a))
    h[edge] = a / np.sqrt(2) * ((1 + 2 / np.pi) * np.sin(np.pi / (4 * a)) + (1 - 2 / np.pi) * np.cos(np.pi / (4 * a)))
    up = np.zeros(chips * sps, complex)
    up[::sps] = total
    hh = np.zeros(len(up))
    hh[:len(h)] = h
    hh = np.roll(hh, -span * sps)
    return norm_peak(np.fft.ifft(np.fft.fft(up) * np.fft.fft(hh))).astype(np.complex64)


# ------------------------------------------------------------------ OFDM

def ofdm_symbols(grid, nfft, cps, window):
    """grid: (nsym, nsc) on subcarriers centred on DC (index list in `k`). CP-OFDM with a raised-cosine
    overlap of `window` samples, circular over the whole record so that it repeats cleanly."""
    ks, rows = grid
    total = sum(nfft + cp for cp in cps)
    out = np.zeros(total, complex)
    ramp = 0.5 - 0.5 * np.cos(np.pi * (np.arange(window) + 0.5) / window)
    pos = 0
    for row, cp in zip(rows, cps):
        if row is not None:
            f = np.zeros(nfft, complex)
            f[ks % nfft] = row
            s = np.fft.ifft(f) * nfft / np.sqrt(len(ks))
            ext = np.concatenate([s[-cp:], s, s[:window]])
            ext[:window] *= ramp
            ext[-window:] *= ramp[::-1]
            idx = (pos + np.arange(len(ext))) % total
            np.add.at(out, idx, ext)
        pos += nfft + cp
    return out


def nr_carrier(bw, mod_bits, fs, tdd):
    """10 ms FR1 frame, 30 kHz SCS, all resource blocks loaded with `mod_bits` QAM"""
    n_rb = {20e6: 51, 100e6: 273}[bw]
    nfft = int(round(fs / 30e3))
    assert abs(nfft * 30e3 - fs) < 1 and nfft & (nfft - 1) == 0
    n_sc = 12 * n_rb
    ks = np.arange(n_sc) - n_sc // 2
    cp_long, cp = 352 * nfft // 4096, 288 * nfft // 4096
    rows, cps = [], []
    for slot in range(20):
        # 38.141 TDD configuration, 30 kHz: DDDDDDDSUU per 5 ms, S slot = 6 DL, 4 guard, 4 UL symbols
        kind = "DDDDDDDSUU"[slot % 10] if tdd else "D"
        for sym in range(14):
            dl = kind == "D" or (kind == "S" and sym < 6)
            rows.append(qam(n_sc, 2 if sym in (2, 11) else mod_bits) if dl else None)
            cps.append(cp_long if sym == 0 else cp)
    x = ofdm_symbols((ks, rows), nfft, cps, window=cp // 4)
    assert len(x) == int(round(fs * 10e-3))
    return x


def nr(bw, mod_bits, fs, tdd):
    return norm_peak(nr_carrier(bw, mod_bits, fs, tdd)).astype(np.complex64)


def nr_dual100(mod_bits, tdd):
    """two 100 MHz carriers at -50 / +50 MHz, at the DAC rate"""
    out = 0
    for f0 in (-50e6, 50e6):
        c = signal.resample(nr_carrier(100e6, mod_bits, 122.88e6, tdd), int(round(FS_DAC * 10e-3)))
        out = out + c * np.exp(2j * np.pi * f0 * np.arange(len(c)) / FS_DAC)
    return norm_peak(out).astype(np.complex64)


def wifi_160_4096qam(tdd):
    """EHT 160 MHz: 2 x 996-tone RU at 78.125 kHz, 12.8 us + 0.8 us GI, 4096-QAM, 2 ms record.
    Built at 320 MSPS (4096-point IFFT) and resampled to 245.76 MSPS."""
    nfft, gi = 4096, 256
    ks = np.concatenate([np.arange(-1012, -514), np.arange(-509, -11), np.arange(12, 510), np.arange(515, 1013)])
    total = 640000                              # 2 ms at 320 MSPS
    sym = nfft + gi
    out = np.zeros(total, complex)
    preamble = 16 * 320                         # 16 us of training before the data of each PPDU

    def ppdu(start, nsym):
        rows = [qam(len(ks), 2) for _ in range(3)] + [qam(len(ks), 12) for _ in range(nsym)]
        cps = [(preamble - 3 * nfft) // 3 if i < 3 else gi for i in range(3 + nsym)]
        cps = [max(cp, gi) for cp in cps]
        x = ofdm_symbols((ks, rows), nfft, cps, window=32)
        out[(start + np.arange(len(x))) % total] += x

    if tdd:                                     # four PPDUs with gaps, about 70 % on air
        for i in range(4):
            ppdu(i * total // 4, 22)
    else:                                       # continuous: fill the record exactly
        rows = [qam(len(ks), 12) for _ in range(total // sym)]
        cps = [gi] * len(rows)
        cps[-1] += total - sum(nfft + c for c in cps)
        out[:] = ofdm_symbols((ks, rows), nfft, cps, window=32)
    y = signal.resample(out, total * 96 // 125)
    return norm_peak(y).astype(np.complex64)


# ------------------------------------------------------------------ list

def two_channels(a, b):
    """channel-interleaved Tx1, Tx2 (cf32 I, Q of Tx1 then of Tx2)"""
    return np.stack([a, b], axis=1).ravel().astype(np.complex64)


def catalogue():
    f = FS_DAC
    w = [
        ("cw_10mhz", f, "CW +10 MHz -12 dBFS", lambda: cw([10e6], -12)),
        ("cw_2tone", f, "two tones +40 / +41 MHz, -12 dBFS each", lambda: cw([40e6, 41e6], -12)),
        ("cw_10mhz_tdd", f, "CW +10 MHz, on 0.25 ms of every 0.5 ms", lambda: tdd_gate(cw([10e6], -12), 245760, 122880)),
        ("wcdma_tm1_fdd", 61.44e6, "WCDMA TM1-like, 64 DPCH, FDD", wcdma_tm1),
        ("wifi160_4096qam", 245.76e6, "Wi-Fi 160 MHz 4096-QAM, continuous", lambda: wifi_160_4096qam(False)),
        ("wifi160_4096qam_tdd", 245.76e6, "Wi-Fi 160 MHz 4096-QAM, PPDUs with gaps", lambda: wifi_160_4096qam(True)),
    ]
    for tm, bits in (("tm11_qpsk", 2), ("tm31_64qam", 6), ("tm31a_256qam", 8)):
        for tdd in (False, True):
            d = "tdd" if tdd else "fdd"
            w += [
                (f"nr20_{tm}_{d}", 61.44e6, f"NR 20 MHz {tm} {d.upper()}", lambda b=bits, t=tdd: nr(20e6, b, 61.44e6, t)),
                (f"nr100_{tm}_{d}", 122.88e6, f"NR 100 MHz {tm} {d.upper()}", lambda b=bits, t=tdd: nr(100e6, b, 122.88e6, t)),
                (f"nr2x100_{tm}_{d}", f, f"NR 2 x 100 MHz {tm} {d.upper()}", lambda b=bits, t=tdd: nr_dual100(b, t)),
            ]
    w += [
        ("2t_cw", f, "Tx1 CW +10 MHz, Tx2 CW -20 MHz, -12 dBFS", lambda: two_channels(cw([10e6], -12), cw([-20e6], -12))),
        ("2t_nr100_tm31a_256qam_tdd", 122.88e6, "NR 100 MHz tm31a TDD, independent data on Tx1 and Tx2",
         lambda: two_channels(nr(100e6, 8, 122.88e6, True), nr(100e6, 8, 122.88e6, True))),
    ]
    return w


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("outdir")
    ap.add_argument("--only", help="comma separated names")
    args = ap.parse_args()
    os.makedirs(args.outdir, exist_ok=True)
    only = set(args.only.split(",")) if args.only else None
    for name, fs, text, make in catalogue():
        if only and name not in only:
            continue
        x = make()
        chans = 2 if name.startswith("2t_") else 1
        assert len(x) % (16 * chans) == 0, name
        path = os.path.join(args.outdir, name + ".cf32")
        x.tofile(path)
        p = np.abs(x) ** 2
        rms, peak = 10 * np.log10(p.mean()), 10 * np.log10(p.max())
        with open(os.path.join(args.outdir, name + ".json"), "w") as f:
            json.dump(dict(sample_rate=fs, channels=chans, samples=len(x) // chans, description=text,
                           rms_dbfs=round(float(rms), 2), peak_dbfs=round(float(peak), 2)), f, indent=1)
        print(f"{name:24s} {fs / 1e6:7.2f} MSPS {len(x) // chans:8d} samples x {chans}  rms {rms:6.1f}  peak {peak:5.1f} dBFS")


if __name__ == "__main__":
    main()
