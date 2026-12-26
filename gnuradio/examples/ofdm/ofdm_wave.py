# SPDX-License-Identifier: GPL-3.0-or-later
"""Loopable full-band OFDM waveform and burst demodulation, both done with the GNU Radio modem in this directory.

Air frame = 7 OFDM symbols from ofdm_tx (2 preamble + 1 header + 4 payload) + 1 empty symbol: without the gap the
Schmidl-Cox detector misses about half of the back-to-back frames.
"""
import os
import numpy as np
from gnuradio import gr, blocks
import kc705_ofdm as K
import qam_blocks as Q
from ofdm_txrx_qam import ofdm_rx

SYM = K.FFT_LEN + K.CP_LEN
BURST = 7 * SYM
FRAME = 8 * SYM                                       # samples per frame on the air
PKT_BITS = K.PKT_BYTES * 8                            # payload bits per frame (CRC, header, pilots not counted)


def net_rate(fs):
    """Payload bit rate of the continuous waveform at sample rate fs."""
    return PKT_BITS * fs / FRAME


def make_waveform(path, npkt=K.NPKT, scale=0.2):
    """Write npkt frames (complex64, RMS of the active symbols = scale) to path. npkt = NPKT loops without a seq jump."""
    tb = gr.top_block()
    v = blocks.file_sink(8, path + ".tmp")
    tx = K.ofdm_transmitter(scale)
    tb.connect(tx, blocks.head(8, BURST * npkt), v)
    tb.run()
    v.close()
    x = np.fromfile(path + ".tmp", np.complex64).reshape(npkt, BURST)
    os.remove(path + ".tmp")
    out = np.zeros((npkt, FRAME), np.complex64)
    out[:, :BURST] = x
    out.tofile(path)
    return out.size


def demod(x, workfile, cfo_correct=False):
    """Demodulate one contiguous piece of ORx samples. Returns the frame statistics and equalised points."""
    x = np.asarray(x, np.complex64)
    # The ORx LO leakage at 0 Hz is stronger than the OFDM signal (18 dB on the bench) and is perfectly periodic, which
    # is what the Schmidl-Cox detector looks for: remove it. The modem leaves the DC carrier empty.
    (x - x.mean()).tofile(workfile)
    tb = gr.top_block()
    rx = ofdm_rx(cfo_correct=cfo_correct, **K.make_modem_params())
    o, s = blocks.vector_sink_b(), blocks.vector_sink_c()
    tb.connect(blocks.file_source(8, workfile, False), rx, o)
    rx.connect(rx.payload_symbols, s)
    tb.run()
    L = K.PKT_BYTES + 4
    d = np.array(o.data(), np.uint8)
    an = K.analyzer()
    for i in range(len(d) // L):
        an.handle(d[i * L:(i + 1) * L])
    # Lost frames: the sequence gaps, limited to what the piece can hold (a damaged sequence number fakes a large gap,
    # and frames missing at either end leave no gap)
    n = len(x) // FRAME
    an.lost = int(np.clip(an.lost, max(0, n - 1 - an.rx), max(0, n + 1 - an.rx)))
    p = np.array(s.data(), np.complex64)
    evm = None
    if len(p):
        g = np.clip(np.rint(p.real * Q.SCALE + 15.5), 0, 31) - 15.5 + 1j * (np.clip(np.rint(p.imag * Q.SCALE + 15.5), 0, 31) - 15.5)
        evm = float(10 * np.log10((abs(p * Q.SCALE - g) ** 2).mean() / (abs(g) ** 2).mean() + 1e-12))
    return dict(rx=an.rx, ok=an.ok, bad=an.bad, lost=an.lost, bits=an.bits, err=an.err_bits, evm=evm, points=p)


class OfdmWave:
    """Same interface as nr_tm.NrTm, for the GUI."""
    name, bps, unit, unit_bits = "OFDM 1024-QAM", K.BPS, FRAME, PKT_BITS

    def make_waveform(self, path, scale=0.2):
        return make_waveform(path, scale=scale)

    def demod(self, x, workfile):
        return demod(x, workfile)


def wave_by_name(name):
    if name == "ofdm":
        return OfdmWave()
    from gr_kc705 import nr_tm
    return nr_tm.NrTm({"nr256": 8, "nr1024": 10}[name])
