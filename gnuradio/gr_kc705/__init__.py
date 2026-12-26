# SPDX-License-Identifier: MIT
"""GNU Radio source / sink for the KC705 + ADRV9008 board (through gr-soapy and the kc705 SoapySDR driver).

    from gr_kc705 import kc705_source, kc705_sink

Both are hierarchical blocks around gr-soapy that fill in the board's settings:

* kc705_source : the ORx path (the board has ONE receive channel; antennas ORX1 / ORX2).
* kc705_sink   : Tx1 and/or Tx2 (nchan = 1 or 2; two channels need a host link that carries them, see docs/host.md).

Tx and ORx share the RF PLL, so the last frequency set wins unless the use case is fdd_2t1r_split
(then RX tunes the AUX LO).  Rates: the FPGA resamples by 1, 2, 4, 8 from the profile rate (491.52 MSPS for
the default profile), so 245.76 / 122.88 / 61.44 MSPS are available; sink and source must use rates the host
link carries (SoapySDRUtil --probe shows `stream_rates`; PCIe Gen2 x4: Tx <= 122.88, ORx <= 245.76 MSPS).
"""
from gnuradio import gr, soapy

DEFAULT_DEV = "driver=kc705,transport=pcie"


def _settings(dev_settings):
    return {k: str(v) for k, v in dev_settings.items() if v not in (None, "")}


class kc705_source(gr.hier_block2):
    def __init__(self, samp_rate=61.44e6, freq=2.4e9, gain=0.0, antenna="ORX1", bandwidth=0.0,
                 dev=DEFAULT_DEV, orx_source="jesd", use_case="", profile="", stream_args="", **extra):
        gr.hier_block2.__init__(self, "KC705 Source", gr.io_signature(0, 0, 0),
                                gr.io_signature(1, 1, gr.sizeof_gr_complex))
        d = dev
        if use_case:
            d += ",use_case=" + use_case
        if profile:
            d += ",profile=" + profile
        self.src = soapy.source(d, "fc32", 1, "", stream_args, [""], [""])
        for k, v in _settings(dict(orx_source=orx_source, **extra)).items():
            self.src.write_setting(k, v)
        self.src.set_sample_rate(0, samp_rate)
        self.src.set_gain_mode(0, False)
        self.src.set_gain(0, gain)
        self.src.set_antenna(0, antenna)
        if bandwidth:
            self.src.set_bandwidth(0, bandwidth)
        self.src.set_frequency(0, freq)
        self.connect(self.src, self)

    def set_freq(self, f): self.src.set_frequency(0, f)
    def set_gain(self, g): self.src.set_gain(0, g)
    def set_antenna(self, a): self.src.set_antenna(0, a)
    def write_setting(self, k, v): self.src.write_setting(k, str(v))
    def read_sensor(self, k): return self.src.read_sensor(k)


class kc705_sink(gr.hier_block2):
    def __init__(self, samp_rate=61.44e6, freq=2.4e9, gain=-20.0, nchan=1, bandwidth=0.0,
                 dev=DEFAULT_DEV, use_case="", profile="", stream_args="", **extra):
        gr.hier_block2.__init__(self, "KC705 Sink", gr.io_signature(nchan, nchan, gr.sizeof_gr_complex),
                                gr.io_signature(0, 0, 0))
        d = dev
        if use_case:
            d += ",use_case=" + use_case
        if profile:
            d += ",profile=" + profile
        self._nch = nchan
        self.snk = soapy.sink(d, "fc32", nchan, "", stream_args, [""], [""])
        for k, v in _settings(extra).items():
            self.snk.write_setting(k, v)
        for ch in range(nchan):
            self.snk.set_sample_rate(ch, samp_rate)
            self.snk.set_gain(ch, gain)       # TX gain = minus the attenuation, 0 .. -41.95 dB (0.05 dB steps)
            if bandwidth:
                self.snk.set_bandwidth(ch, bandwidth)
            self.snk.set_frequency(ch, freq)
        for ch in range(nchan):
            self.connect((self, ch), (self.snk, ch))

    def set_freq(self, f):
        for ch in range(self.nchan()): self.snk.set_frequency(ch, f)
    def nchan(self): return self._nch
    def set_gain(self, g, ch=0): self.snk.set_gain(ch, g)
    def write_setting(self, k, v): self.snk.write_setting(k, str(v))


from .nr_blocks import nr_tm_source, nr_tm_receiver  # noqa: E402
