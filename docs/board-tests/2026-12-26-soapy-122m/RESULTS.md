# Soapy kc705 module at 61.44 / 122.88 MSPS, 2026-12-26

Board powered, PCIe Gen2 x4 (`host link PCIe Gen2 x4, 1.60 GB/s`), FPGA 0.2.0 (6d79d02c), profile tx491_orx491.
Host: host PC (i7-6700, 8 threads), GNU Radio 3.10.1.1, SoapySDR module built from this branch and loaded as the `kc705`→`kc7x5`
renamed copy (the installed older module collides). 64 KB blocking reads as in libkc705 (no change). Tx at 2.4 GHz, Tx gain -10 dB,
cable Tx -> 20 dB attenuator -> ORx1, ORx gain 0 dB. Nothing was power-cycled, no sudo.
All logs: `raw/`. Scripts: `soapy_bench.py` (Python Soapy, ORx only or Tx+ORx), `gr_orx_null.py` (gr-soapy ORx -> head -> null sink),
`gui_txrx.py` (my minimal GUI, 20 s only), the GUI used for the OFDM runs is `gnuradio/examples/ofdm/kc705_ofdm_gui.py` (Qt, 60 s each).

## 1. ORx only, Python Soapy loop, 60 s (`raw/orx61.log`, `raw/orx122.log`)
| rate | samples | expected | ratio | avg | overflow returns |
|---|---|---|---|---|---|
| 61.44 MSPS | 3 686 430 720 | 3 686 403 120 | 1.00001 | 61.440 MS/s | 0 |
| 122.88 MSPS | 4 533 041 152 | 7 372 806 973 | 0.615 | 75.551 MS/s | 1 315 430 |

`top -H` mid-run in `raw/orx*.top`. The Python loop itself (numpy copy per 64 K block, one thread holding the GIL) is part of this limit.

## 2. ORx only, GNU Radio gr-soapy source -> head -> null sink, 30 s of samples (`raw/null*.out`)
| rate | wall time incl. start-up | `sO` marks | note |
|---|---|---|---|
| 61.44 | 40.49 s | 1 | |
| 122.88 | 40.27 s | 7515 | |
The wall time includes about 10 s of start-up (radio initialisation, seen in the GUI log as rate 0 until t = 10 s), so the ratio is not 0.74;
I did not time the start-up separately, so these two runs show the number of overflow marks, not an exact rate.
Threads at 122.88 (top -H mid-run): source 80 %, head 60 %, null_sink 47 %, no single thread at 100 %.

## 3. Tx + ORx with the OFDM GUI, 60 s each (`raw/gui61.*`, `raw/gui122.*`)
Waveform: 1024-QAM OFDM from `kc705_ofdm_gui.py` (looped file -> kc705_sink, kc705_source -> spectrum / waterfall, demodulated in a worker
process from sampled blocks). Screenshots: `raw/gui61.png`, `raw/gui122.png`.

| | 61.44 MSPS | 122.88 MSPS |
|---|---|---|
| ORx measured rate, 1 s samples (min / mean / max) | 55.74 / 59.52 / 61.52 | 76.39 / 105.3 / 121.1 |
| `sO` (ORx overflow) marks in stdout (counted live; the stored stdout has the runs collapsed to `[many sO]`) | 41 | 112 604 |
| `sU` (Tx underflow) marks | 0 | 0 |
| ORx level (dBFS, includes DC spike) | -28.7 | -29.0 |
| packets checked / ok / bad / lost | 5949 / 0 / 4 / 5945 | 4856 / 0 / 13 / 4843 |
| BER (of the few decodable packets) | 0.39 | 0.47 |
| EVM | -12.1 dB | not measurable |
| net bit rate (error-free packets only) | 0 Mb/s | 0 Mb/s |
| gross payload bit rate shown | 224.0 Mb/s | 421.3 Mb/s |
| FPGA overflow / underflow counters | not read: the GUI's board-counter read fails (`ValueError('stoll')`, "板上计数读取失败") | same |

Threads at the middle of each run (`raw/gui*.top`): at both rates the Soapy sink thread (`sink25`) is at 94-100 % of one core, the source thread at 60-75 %,
the main Python process threads and GR stream_to_vector threads 25-55 % each. The PC has idle cores.

## What this shows
* 61.44 MSPS ORx alone is exactly real time with no overflow (Python loop). With Tx and the full GUI running the ORx still averages 59.5 MS/s with 41 `sO`.
* 122.88 MSPS ORx alone does not hold real time in either host path used here (Python loop 75.6 MS/s; gr-soapy 7 515 `sO` marks in 30 s).
  With Tx + GUI the ORx averages 105 MS/s and `sO` appears about every 0.5 ms of wall time.
* The Soapy Tx sink thread is the busiest thread at both rates (94-100 % of a core). That is the first candidate bottleneck; I did not isolate it
  (for example Tx alone, or a CS16 sink without the CF32 conversion). **This is a measurement of where CPU goes, not a proven cause.**
* No packet decoded correctly at either rate, even at 61.44 MSPS where the ORx rate is real time. In the 61.44 spectrum the OFDM band stands about
  25 dB above the out-of-band floor and 40 dB below the DC spike; the constellation is not resolvable (EVM -12 dB). 1024-QAM needs roughly 35-40 dB.
  So at Tx gain -10 dB and ORx gain 0 dB through the 20 dB attenuator the link SNR is too low for 1024-QAM, independent of the host rate.
  At 122.88 the waterfall also shows horizontal bursts (signal present only part of the time), consistent with Tx gaps, but `sU` stayed 0.
  I did not raise the Tx gain (the test card set -10 dB).
* The `sim` mode of the same GUI shows the demodulator chain works (447.9 Mb/s, 1370/1370 ok, BER 0, `/tmp/sim.png` not kept).

## Not done
* No FPGA/libkc705 stream statistics (overflow/underflow/sequence counters): the Soapy `readSetting` has no such key and the GUI's board read fails with `stoll`.
* No Tx-only run, no CS16 stream format run, no change of read sizes (as instructed).

## Analysis after the run (cloud, no board)
Corrects two statements above.

1. **No packet decoded: the ORx DC spike, not the SNR.** The LO leakage at 0 Hz is about 18 dB above the whole OFDM signal
   (-28.7 dBFS against about -47 dBFS). It is perfectly periodic, so the Schmidl-Cox detector triggers on it. Reproduced
   in simulation at 45 dB SNR with a DC of -28.7 dBFS: 2 of 29 frames found, EVM -19 dB; with the mean of each piece removed 29 of
   29 correct, EVM -43.4 dB. The SNR of the bench link is therefore still unknown.
2. **`sU` = 0 says nothing about Tx gaps.** `writeStream` of this driver never returns UNDERFLOW, so gr-soapy cannot print it.
   The gaps in the waterfall are Tx underflows as far as can be told; the FPGA counter has to confirm it.
3. **Tx sink at 100 % of a core:** CF32 -> SC16 conversion in libkc705 branched on the sign of every sample: 93 MS/s at most in a
   cloud benchmark. Rewritten with SSE2, same output bit for bit: 2759 MS/s there.
4. **ORx stuck at 75.6 MS/s:** the Soapy stream used 8192-byte packets. One C2H read returns one packet; 75.55 MS/s / 2048 samples
   = 36.9 k reads/s. `orx_stream_bench`, which is clean at 122.88, uses 65504 bytes. The Soapy module now does too on PCIe.
5. **Counters (`stoll`):** gr-soapy 3.10.1's Python `read_sensor()` returns the `value` field of the sensor description, which the driver
   left empty. The driver now fills it.

Items 3 to 5 pass the host tests (83 of 83, simulator) and are not yet verified on the board.
