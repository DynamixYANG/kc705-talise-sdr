# SPDX-License-Identifier: MIT
"""5G NR test-model style downlink, 100 MHz / 30 kHz SCS / 273 RB = 4096-point FFT at 122.88 MSPS, and its demodulator.

One 10 ms FDD frame, looped.  Every slot: PDSCH on all 273 RB and 14 symbols, DM-RS type 1 on symbols 2 and 11 (comb 0, +3 dB,
comb 1 empty), PN23 payload without channel coding, QAM mapping of TS 38.211 5.1 (256-QAM as in TM3.1a, 1024-QAM as in TM3.1b).
Not a conformance signal: no PDCCH, no SSB, DM-RS scrambling identity 0 and n_SCID 0, no upconversion phase correction.

The receiver only uses the DM-RS to find the timing and the channel.  The payload is compared afterwards for BER and EVM.
The subcarrier at 0 Hz is left out of the results: the LO leakage of the ORx sits on it.
"""
import numpy as np
from scipy import fft as sfft

FS = 122.88e6
NFFT, NSC = 4096, 3276
K = np.arange(NSC) - NSC // 2                          # subcarrier offsets from the carrier centre
CPS = [352] + [288] * 13                               # one slot, 0.5 ms
SLOT = sum(CPS) + 14 * NFFT                            # 61440 samples
NSLOT = 20
DMRS = (2, 11)
DATA = [s for s in range(14) if s not in DMRS]
P = np.arange(0, NSC, 2)                               # DM-RS comb
STARTS = np.cumsum([0] + [c + NFFT for c in CPS[:-1]]) + np.array(CPS)   # first sample after each CP
USE = K != 0
BACK = 144                                             # FFT window starts this many samples inside the CP
_WIN = np.exp(2j * np.pi * K * BACK / NFFT).astype(np.complex64)


def _gold(cinit, n):
    """TS 38.211 5.2.1"""
    N = 1600 + n + 31
    a, b = np.zeros(N, np.uint8), np.zeros(N, np.uint8)
    a[0] = 1
    b[:31] = [(cinit >> i) & 1 for i in range(31)]
    for i in range(0, N - 31, 28):                     # taps at most 3 apart from i, so 28 new bits at a time are safe
        m = min(28, N - 31 - i)
        a[i + 31:i + 31 + m] = a[i + 3:i + 3 + m] ^ a[i:i + m]
        b[i + 31:i + 31 + m] = b[i + 3:i + 3 + m] ^ b[i + 2:i + 2 + m] ^ b[i + 1:i + 1 + m] ^ b[i:i + m]
    return (a ^ b)[1600:1600 + n]


def _dmrs(slot, sym):
    """TS 38.211 7.4.1.1.1, N_ID = 0, n_SCID = 0"""
    c = _gold((2 ** 17 * (14 * slot + sym + 1)) % 2 ** 31, 2 * len(P)).astype(np.float32)
    return ((1 - 2 * c[0::2]) + 1j * (1 - 2 * c[1::2])).astype(np.complex64)    # sqrt(2) x unit QPSK = +3 dB


def _pn23(n):
    b = np.ones(n + 23, np.uint8)
    for i in range(23, n + 23, 18):
        m = min(18, n + 23 - i)
        b[i:i + m] = b[i - 23:i - 23 + m] ^ b[i - 18:i - 18 + m]
    return b[23:]


def _axis_table(nb):
    """bits (MSB first) -> odd amplitude, TS 38.211 5.1"""
    t = np.zeros(1 << nb, np.float32)
    for v in range(1 << nb):
        s = [1 - 2 * ((v >> (nb - 1 - i)) & 1) for i in range(nb)]
        a = s[-1]
        for i in range(nb - 2, -1, -1):
            a = s[i] * ((1 << (nb - 1 - i)) - a)
        t[v] = a
    return t


class NrTm:
    def __init__(self, bps):
        self.bps, h = bps, bps // 2
        self.unit = SLOT
        self.unit_bits = NSC * len(DATA) * bps         # payload bits per slot, uncoded
        self.name = "5G NR 100 MHz TM3.1%s, %d-QAM" % ({8: "a", 10: "b"}[bps], 1 << bps)
        tab = _axis_table(h)
        self.inv = np.argsort(tab).astype(np.uint16)   # level index -> bits
        self.scale = np.float32(np.sqrt(2 * (4 ** h - 1) / 3))
        self.half = (1 << h) - 1
        bits = _pn23(NSLOT * self.unit_bits).reshape(-1, bps)
        w = (1 << np.arange(h - 1, -1, -1)).astype(np.uint16)
        self.iv = (bits[:, 0::2] @ w).astype(np.uint16).reshape(NSLOT, len(DATA), NSC)
        self.qv = (bits[:, 1::2] @ w).astype(np.uint16).reshape(NSLOT, len(DATA), NSC)
        self.ref = ((tab[self.iv] + 1j * tab[self.qv]) / self.scale).astype(np.complex64)
        self.pil = np.array([[_dmrs(s, l) for l in DMRS] for s in range(NSLOT)])
        self._sync = None

    def _frame(self, with_data=True):
        g = np.zeros((NSLOT, 14, NFFT), np.complex64)
        if with_data:
            g[:, np.array(DATA)[:, None], K % NFFT] = self.ref
        g[:, np.array(DMRS)[:, None], K[P] % NFFT] = self.pil
        t = sfft.ifft(g, axis=2, norm="ortho") * np.sqrt(NFFT / NSC)
        x = np.empty((NSLOT, SLOT), np.complex64)
        for l in range(14):
            a = STARTS[l]
            x[:, a:a + NFFT] = t[:, l]
            x[:, a - CPS[l]:a] = t[:, l, -CPS[l]:]
        return x.ravel()

    def make_waveform(self, path, scale=0.2):
        x = self._frame() * np.float32(scale)
        pk = np.abs(np.r_[x.real, x.imag]).max()
        assert pk < 1.0, "waveform clips"
        x.astype(np.complex64).tofile(path)
        return x.size

    def net_rate(self, fs):
        return self.unit_bits * fs / self.unit

    def demod(self, x, workfile=None):
        x = np.asarray(x, np.complex64)
        x = x - x.mean()
        N = NSLOT * SLOT
        if self._sync is None:
            self._sync = np.conj(sfft.fft(self._frame(False)))
        M = SLOT + 2 * NFFT                            # always holds two DM-RS symbols
        c = np.abs(sfft.ifft(sfft.fft(x[:M], N) * self._sync))
        off = (N - int(c.argmax())) % N                # position of x[0] in the frame; correlation peaks at -off
        first = -(-off // SLOT)
        r = dict(rx=0, ok=0, bad=0, lost=0, bits=0, err=0, evm=None, points=np.zeros(0, np.complex64),
                 sc_err=np.zeros(NSC), sc_e2=np.zeros(NSC), slot_err=[])   # per subcarrier / per slot, to locate errors
        e2 = 0.0
        pts = []
        sl = first
        while True:
            a = sl * SLOT - off
            if a + SLOT > len(x):
                break
            s = sl % NSLOT
            sl += 1
            Y = sfft.fft(np.stack([x[a + p - BACK:a + p - BACK + NFFT] for p in STARTS]), axis=1, norm="ortho")[:, K % NFFT] * _WIN
            H = (Y[list(DMRS)][:, P] / self.pil[s])
            # neighbouring pilots agree when timing and data are intact (a gap in the stream breaks this)
            coh = [abs((h[1:] * h[:-1].conj()).sum()) / ((abs(h) ** 2).sum() + 1e-30) for h in H]
            if min(coh) < 0.5:
                r["lost"] += 1
                continue
            h = H.mean(0)
            w = np.ones(19, np.float32)                # 19-pilot moving average, shorter at the band edges
            pn = np.abs(K[P]) > 1                      # the pilot nearest 0 Hz carries the LO leakage
            hs = np.convolve(h * pn, w, "same") / np.convolve(pn.astype(np.float32), w, "same")
            hh = np.interp(K, K[P], hs.real) + 1j * np.interp(K, K[P], hs.imag)
            z = Y[DATA] / hh
            u = np.clip(np.rint((z.real * self.scale + self.half) / 2), 0, self.half).astype(np.int32)
            v = np.clip(np.rint((z.imag * self.scale + self.half) / 2), 0, self.half).astype(np.int32)
            eb = (_POP[self.inv[u] ^ self.iv[s]] + _POP[self.inv[v] ^ self.qv[s]]).sum(0) * USE
            p2 = (np.abs(z - self.ref[s]) ** 2).mean(0)
            err = int(eb.sum())
            r["sc_err"] += eb
            r["sc_e2"] += p2
            r["slot_err"].append(err)
            r["rx"] += 1
            r["ok" if err == 0 else "bad"] += 1
            r["err"] += err
            r["bits"] += int(USE.sum()) * len(DATA) * self.bps
            e2 += float(p2[USE].mean())
            pts.append(z[1::3, 1::4].ravel())
        if r["rx"]:
            r["evm"] = float(10 * np.log10(e2 / r["rx"] + 1e-12))
            r["points"] = np.concatenate(pts).astype(np.complex64)
        return r


_POP = np.array([bin(i).count("1") for i in range(64)], np.uint8)
