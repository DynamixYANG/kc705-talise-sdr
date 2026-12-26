# 5G NR 256-QAM loop on the KC705 + ADRV9008: live desktop captures

Taken on the host PC desktop on 2026-12-26 at about 16:51 (Helsinki), while the loop was running, one capture per window (xwd by window id).
Setup: LO 3.2 GHz, Tx1 attenuation 0 dB through the 20 dB attenuator to ORx1, ORx gain index 255 (0 dB), 122.88 MSPS (491.52 / 4 on both sides),
NR TM3.1a style 256-QAM waveform, digital rms 0.25. The flow graph was started from GNU Radio Companion (Run > Execute).

| File | Window |
| --- | --- |
| `nr256-data-window.png` | data window made by the GRC flow graph: Tx and ORx spectrum, waterfall, constellation, status panel |
| `nr256-grc-flowgraph.png` | `gnuradio/examples/kc705_nr256_loop.grc` in GNU Radio Companion, run console visible |
| `nr256-talise-gui.png` | Talise Config Tool (PCIe), Receive page: LO 3200 MHz, ORx.DECIM /4, ORx1, gain index 255 |

Values in the data window at the moment of the capture (`nr256-data-window.png`):

| Item | Value |
| --- | --- |
| Running time | 0:06:47 |
| ORx sample rate | 122.87 MSPS |
| Raw bit rate | 629.0 Mb/s |
| Net bit rate (error-free slots) | 89.9 Mb/s |
| Slots checked / error-free / with bit errors | 3328 / 647 (19.44 %) / 2681 (80.56 %) |
| Lost slots | 0 (0.00 %) |
| Bit error rate | 5.07e-06 |
| EVM | -33.4 dB (2.13 %) |
| ORx level | -26.4 dBFS |
| ORx overflows (FPGA), panel | 0 |
| Tx underflows (FPGA), panel | 0 |

FPGA counters read with `kc705ctl status` at the same time: orx_overflows 0, tx_underflows 63. The panel counts from the first value it reads;
the 62 underflows came at stream start, before that, and the counter has not moved since (checked over several minutes).
The net bit rate is the raw rate times the share of error-free slots among the demodulated ones; it moves between about 90 and 121 Mb/s with that share.

Known cosmetic fault in `nr256-talise-gui.png`: the right end of the status bar is cut off ("Underflows 63 · Overflo...").
