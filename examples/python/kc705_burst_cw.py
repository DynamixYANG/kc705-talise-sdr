#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Start a looping DDR3 Tx playback (default: the 10 MHz CW file) through the SoapySDR burst settings and exit.
The FPGA keeps playing after this process ends, so another program (gqrx, GNU Radio) can use the ORx meanwhile.
Stop: kc705_burst_cw.py --stop   (the Tx Injection tab of talise-config also stops it)."""
import argparse, SoapySDR
ap = argparse.ArgumentParser()
ap.add_argument("--args", default="driver=kc705,transport=pcie")
ap.add_argument("--file", default="cw_10mhz.cf32")
ap.add_argument("--chans", default="0")
ap.add_argument("--rate", type=float, default=491.52e6, help="sample rate of the file")
ap.add_argument("--stop", action="store_true")
a = ap.parse_args()
d = SoapySDR.Device(a.args)
if a.stop:
    d.writeRegister("FPGA", 0x5004, 2)   # BURST.CTRL abort
else:
    d.writeRegister("FPGA", 0x5004, 2)   # stop a playback that is still looping: a DDR3 load under it stalls the H2C DMA
    d.setSampleRate(SoapySDR.SOAPY_SDR_TX, 0, a.rate)   # TX.INTERP of the file's rate (a host Tx stream leaves its own)
    d.writeSetting("burst_channels", a.chans)
    d.writeSetting("burst_load", a.file)
    d.writeSetting("burst_repeat", "0")
    d.writeSetting("burst_capture_len", "0")
    d.writeSetting("burst_trigger", "now")
    print("playing", a.file)
