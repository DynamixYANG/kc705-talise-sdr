# SPDX-License-Identifier: GPL-3.0-or-later
"""OFDM / 1024-QAM building blocks for the KC705 GNU Radio tests.

Modem: ofdm_txrx_qam (gr-digital ofdm_tx / ofdm_rx, payload constellation 1024-QAM Gray, BPSK header).
Packets carry  seq(4 B) + pseudo-random bytes (64 fixed patterns, indexed by seq) + 4 B CRC32 added by the Tx.
The analyser regenerates the pattern from the received sequence number, so it can count bit errors, bad packets
and lost packets (sequence gaps).
"""
import threading, time
import numpy as np
from gnuradio import gr, blocks, digital, pdu
import pmt
from ofdm_txrx_qam import ofdm_tx, ofdm_rx

FFT_LEN = 1024
CP_LEN = 64
BPS = 10                                  # 1024-QAM
PKT_BYTES = 3966                          # payload bytes per packet incl. 4-byte seq; +4 CRC = 3970 bytes = 3176 symbols = exactly 4 OFDM symbols of 794
                                          # (limits: 4095 bytes in the 12-bit header length field, multiple of 5)
PILOTS = [-375, -250, -125, 125, 250, 375]
HALF = 400                                # occupied carriers -400..-1, 1..400 (DC empty), minus pilots


def carriers():
    occ = [k for k in list(range(-HALF, 0)) + list(range(1, HALF + 1)) if k not in PILOTS]
    pil = PILOTS
    syms = [(1, 1, 1, -1, 1, -1)]
    # pilot symbol pattern: same BPSK sequence the stock modem uses, repeated per OFDM symbol
    rng = np.random.RandomState(7)
    ps = tuple(tuple(int(v) for v in (rng.randint(0, 2, 1)[0] * 2 - 1) * np.array([1, 1, 1, -1, 1, -1])) for _ in range(128))
    return (occ,), (tuple(pil),), ps


def make_modem_params():
    occ, pil, ps = carriers()
    return dict(fft_len=FFT_LEN, cp_len=CP_LEN, occupied_carriers=occ, pilot_carriers=pil, pilot_symbols=ps,
                bps_header=1, bps_payload=BPS, scramble_bits=True)


def data_rates(fs):
    occ = len(carriers()[0][0])
    sym_rate = fs / (FFT_LEN + CP_LEN)
    return occ, sym_rate, occ * BPS * sym_rate


_PAT = np.random.RandomState(1234).randint(0, 256, size=(64, PKT_BYTES - 4)).astype(np.uint8)


NPKT = 1024                               # packets in the repeating Tx sequence (seq wraps modulo NPKT)


def make_packets():
    """NPKT packets: 4-byte seq + pseudo-random pattern (one of 64). Returned as one flat byte array + tag offsets."""
    out = np.empty((NPKT, PKT_BYTES), np.uint8)
    for s in range(NPKT):
        out[s, :4] = np.frombuffer(np.uint32(s).tobytes(), np.uint8)
        out[s, 4:] = _PAT[s % 64]
    return out


REF = make_packets()


def packet_source():
    """Endless packets with packet_length tags, from the stock vector_source_b (no Python gr block)."""
    tags = [gr.tag_utils.python_to_tag((i * PKT_BYTES, pmt.intern("packet_length"), pmt.from_long(PKT_BYTES),
                                        pmt.PMT_NIL)) for i in range(NPKT)]
    return blocks.vector_source_b(REF.ravel().tolist(), True, 1, tags)


_POP = np.array([bin(i).count("1") for i in range(256)], dtype=np.uint8)


class analyzer:
    """Loss / error statistics. Not a gr block: poll update() from the main thread with the received (data, tag offsets)."""
    def __init__(self):
        self.reset()

    def reset(self):
        self.t0 = None
        self.last_seq = None
        self.rx = self.ok = self.bad = self.lost = self.bits = self.err_bits = self.ok_bits = 0

    def handle(self, d):
        d = np.asarray(d, dtype=np.uint8)
        if self.t0 is None:
            self.t0 = time.time()
        if len(d) != PKT_BYTES + 4:
            self.bad += 1; self.rx += 1
            return
        seq = int(np.frombuffer(d[:4].tobytes(), np.uint32)[0]) % NPKT
        # the 4 trailing (CRC) bytes are ignored; seq field itself may be corrupted -> fall back to "next"
        if self.last_seq is not None:
            gap = (seq - self.last_seq - 1) % NPKT
            if gap > NPKT // 2:
                seq = (self.last_seq + 1) % NPKT; gap = 0
            self.lost += gap
        self.last_seq = seq
        e = int(_POP[d[:PKT_BYTES] ^ REF[seq]].sum())
        self.rx += 1
        self.bits += PKT_BYTES * 8
        self.err_bits += e
        if e == 0:
            self.ok += 1; self.ok_bits += PKT_BYTES * 8
        else:
            self.bad += 1

    def snapshot(self):
        dt = (time.time() - self.t0) if self.t0 else 0
        exp = self.rx + self.lost
        return dict(dt=dt, rx=self.rx, ok=self.ok, bad=self.bad, lost=self.lost, bits=self.bits,
                    err=self.err_bits, ok_bits=self.ok_bits,
                    raw_bps=self.bits / dt if dt > 0.5 else 0, good_bps=self.ok_bits / dt if dt > 0.5 else 0,
                    ber=self.err_bits / self.bits if self.bits else 0,
                    loss=self.lost / exp if exp else 0, per=(self.bad + self.lost) / exp if exp else 0)


TXNORM = 1 / 29.5                         # unnormalised IFFT: RMS of the raw modem output is ~29.5


class ofdm_transmitter(gr.hier_block2):
    def __init__(self, scale=0.2):
        gr.hier_block2.__init__(self, "ofdm_transmitter", gr.io_signature(0, 0, 0),
                                gr.io_signature(1, 1, gr.sizeof_gr_complex))
        self.src = packet_source()
        self.tx = ofdm_tx(**make_modem_params())
        self.mul = blocks.multiply_const_cc(scale * TXNORM)   # scale = resulting RMS (full scale = 1.0)
        # the modem leaves packet_length/frame tags on the sample stream; strip them so the Rx (or a sink) sees a plain stream
        self.gate = blocks.tag_gate(gr.sizeof_gr_complex, False)
        self.gate.set_single_key("")
        self.connect(self.src, self.tx, self.mul, self.gate, self)

    def set_scale(self, s): self.mul.set_k(s * TXNORM)


class ofdm_receiver(gr.hier_block2):
    """Rx modem -> tagged_stream_to_pdu -> message_debug(store). Poll with poll(an)."""
    def __init__(self):
        gr.hier_block2.__init__(self, "ofdm_receiver", gr.io_signature(1, 1, gr.sizeof_gr_complex),
                                gr.io_signature(0, 0, 0))
        self.rx = ofdm_rx(**make_modem_params())
        self.pdu = pdu.tagged_stream_to_pdu(gr.types.byte_t, "packet_length")
        self.store = blocks.message_debug()
        self.connect(self, self.rx, self.pdu)
        self.msg_connect(self.pdu, "pdus", self.store, "store")
        self.npolled = 0

    def poll(self, an, maxn=100000):
        n = min(self.store.num_messages(), self.npolled + maxn)
        for i in range(self.npolled, n):
            an.handle(pmt.to_python(pmt.cdr(self.store.get_message(i))))
        self.npolled = n
