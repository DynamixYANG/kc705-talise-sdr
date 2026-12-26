# SPDX-License-Identifier: GPL-3.0-or-later
"""Bytes <-> 1024-QAM symbol blocks (tagged stream), numpy.  Point set / bit mapping = gr-digital qam_constellation(1024)."""
import numpy as np
from gnuradio import gr
from gnuradio.digital import qam

_C = qam.qam_constellation(1024, differential=False)
POINTS = np.array(_C.points(), dtype=np.complex64)          # index k -> point
_d = (POINTS.real.max() - POINTS.real.min()) / 31
_I = np.round(POINTS.real / _d + 15.5).astype(int)
_Q = np.round(POINTS.imag / _d + 15.5).astype(int)
INV = np.zeros((32, 32), dtype=np.uint16)
INV[_I, _Q] = np.arange(1024)
assert len(np.unique(_I * 32 + _Q)) == 1024
SCALE = np.float32(1 / _d)


def constellation():
    return _C

from gnuradio import blocks, digital

# Python gr blocks segfault with GR 3.10.1.1 (gateway calls Python without the GIL), so the 1024-QAM mapper is built
# only from stock C++ blocks.  Square 32x32 grid, Gray code per axis (5 bits I + 5 bits Q), same points as
# gr-digital qam_constellation(1024) (that object is still used for the equaliser decisions).
LEVELS = np.unique(np.round(POINTS.real / _d + 15.5).astype(int))        # 0..31 grid indices
assert len(LEVELS) == 32
_g2b = np.zeros(32, int)
for _j in range(32):
    _g2b[_j ^ (_j >> 1)] = _j                                              # gray value v -> level index j
UNIT = 1000                                                                # short-int units per half grid step


def _tab_tx():
    return [int((2 * _g2b[v] - 31) * UNIT) for v in range(32)]


class qam1024_mod(gr.hier_block2):
    """bytes -> 1024-QAM complex symbols.  5 bytes = 8 x 5-bit groups = 4 symbols; MSB first, I group then Q group."""
    def __init__(self, tag="packet_length"):
        gr.hier_block2.__init__(self, "qam1024_mod", gr.io_signature(1, 1, 1), gr.io_signature(1, 1, 8))
        rp = blocks.repack_bits_bb(8, 5, tag, False, gr.GR_MSB_FIRST)
        tab = digital.chunks_to_symbols_bf([float(x) for x in _tab_tx()], 1)
        f2s = blocks.float_to_short(1, 1.0)
        # complex = (I + jQ) * scale ; grid spacing 2*UNIT*scale = _d_real  -> scale_factor divides: 2*UNIT/_d
        i2c = blocks.interleaved_short_to_complex(False, False, float(2 * UNIT / _d))
        ml = blocks.tagged_stream_multiply_length(gr.sizeof_gr_complex, tag, 0.5)
        for b in (rp, tab, f2s, i2c, ml):
            b.set_min_output_buffer(1 << 17)        # a whole packet (3276 symbols) must fit downstream
        self.connect(self, rp, tab, f2s, i2c, ml, self)


class qam1024_demod(gr.hier_block2):
    """1024-QAM complex symbols -> bytes (hard decision per axis)."""
    def __init__(self, tag="packet_length"):
        gr.hier_block2.__init__(self, "qam1024_demod", gr.io_signature(1, 1, 8), gr.io_signature(1, 1, 1))
        c2i = blocks.complex_to_interleaved_short(False, float(2 * UNIT / _d))
        ml = blocks.tagged_stream_multiply_length(gr.sizeof_short, tag, 2.0)
        s2f = blocks.short_to_float(1, float(2 * UNIT))            # (2j-31)/2 = j-15.5
        add = blocks.add_const_ff(15.5)                            # exactly j on clean input; float_to_uchar rounds to nearest
        f2u = blocks.float_to_uchar()
        gray = digital.map_bb([int(j ^ (j >> 1)) for j in range(256)])
        rp = blocks.repack_bits_bb(5, 8, tag, False, gr.GR_MSB_FIRST)
        for b in (c2i, ml, s2f, add, f2u, gray, rp):
            b.set_min_output_buffer(1 << 17)
        self.connect(self, c2i, ml, s2f, add, f2u, gray, rp, self)
