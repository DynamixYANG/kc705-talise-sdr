# 3.2 GHz batch, 122.88 MSPS, 2026-12-26 (b4ef204; the author's card: 3.2 GHz, 20 dB attenuator unchanged, Tx <= 0 dB, `--rms` <= 0.25)

Setup as before (Soapy kc7x5 copy, ORx1 via 20 dB, ORx gain 0 dB = index 255). Logs / screenshots / `.npz` (per-subcarrier errors) in `raw/`.

## G. LO_RETUNE (`lo_retune.py`, `raw/G_lo_retune.out`)
No stream running: LO_RETUNE which = 0 (RF PLL), 3 200 000 000 Hz, flags = 1: job returned id 2, GET_LO 3 200 000 000 Hz, locked. Calibration status word before and after identical
(init_cals_done 0x000e1ddf, errors 0x0); the status alone does not show whether the calibrations re-ran. `kc705ctl lo` after the later runs still reads 3200.000000 MHz, locked.

## H. ORx only, 20 pieces x 262144 samples over 10.5 s (`raw/H_orx_pieces.*`)
0 overflow returns. Whole-band power per piece: median -142.30 dB, min -142.33, max -142.28, std 0.01 dB (at 2.4 GHz: std 2.41 dB with +6.4...+7.2 dB bursts). Per-piece max excess over the median (16-bin smoothed) 0.21-0.40 dB.
One narrow line at +42.5 MHz (about 3242.5 MHz), 8.6 dB over the local mean; DC region peak 3.9 dB over the floor.

## I. GUI, 122.88 MSPS, 3.2 GHz, ORX1 (ORx rate after the first 12 s; FPGA counter increments)
| # | wave / Tx gain / rms | s | ORx MS/s min / mean / max | underflows | overflows | slots checked / ok / bad / lost | BER | evm_db | evm_med | ORx level | net Mb/s |
|---|---|---|---|---|---|---|---|---|---|---|---|
| I1 | nr256 / -10 / 0.2 | 30 | 122.84 / 122.88 / 122.93 | 0 | 0 | 409 / 0 / 406 / 3 | 3.94e-2 | -22.05 | -22.05 | -30.0 dBFS | 0 |
| I2 | nr256 / 0 / 0.2 | 60 | 122.72 / 122.89 / 123.07 | 0 | 0 | 815 / 0 / 807 / 8 | 1.11e-3 | -31.61 | -31.58 | -27.3 | 0 |
| I3 | nr256 / 0 / 0.25 | 60 | 122.83 / 122.89 / 122.94 | 0 | 0 | 791 / 185 / 603 / 3 | 3.29e-4 | -33.52 | -33.52 | -26.2 | 137.6 |
| I4 | nr1024 / 0 / 0.25 | 60 | 122.83 / 122.88 / 122.94 | 0 | 0 | 791 / 0 / 790 / 1 | 2.53e-3 | -33.50 | -33.50 | -26.2 | 0 |
| I5 | ofdm / 0 / 0.2 | 60 | 122.79 / 122.89 / 123.00 | 0 | 0 | 6389 / 0 / 6173 / 216 | 0.126 | -30.86 | -30.87 | -27.6 | 0 |
`sO` 0 in all. EVM is flat in time at 3.2 GHz (I2: -31.56 ... -31.61 dB per second; I3: -33.48 ... -33.56), unlike 2.4 GHz. The counter value 69 seen at the start of I3 is the
cumulative FPGA count at GUI start (no step during the run). I6 (10 min) and the raw ORx snapshot follow in the next commit.

## I6. stability run, nr256, Tx 0 dB, rms 0.25, 3.2 GHz, 600 s (`raw/I6_*`)
ORx 122.69 / 122.88 / 123.06 MS/s (min / mean / max after start-up), `sO` 0, FPGA overflows 0 -> 0, **tx_underflows 0 -> 9, all in one step at t = 594.9 s** (none in the first 594 s).
Slots at 600.9 s: 8001 checked / 1597 ok (20.0 %) / 6361 bad / 43 lost (0.5 %); BER 2.37e-4; evm_db -33.39, evm_med -33.42 (per-second evm_db min / median / max -33.52 / -33.45 / -19.40);
ORx level -26.2 dBFS; net bit rate 148.0 Mb/s (error-free slots only; gross 629.1 Mb/s). Stable over time: evm_med at 60 / 180 / 300 / 420 / 540 / 600 s = -33.48 / -33.45 / -33.46 / -33.45 / -33.43 / -33.42;
error-free slot share at the same times 167/788, 500/2383, 823/3987, 1125/5552, 1434/7176, 1594/7987 (21 %, 21 %, 21 %, 20 %, 20 %, 20 %). Mid-run threads (`raw/I6_*.top`): GUI main 44 %, sink 31 %, source 25 %.

## Raw ORx snapshot for the demodulator work (`raw/I_snap.npz`, `snap.py`)
`x`: int16, shape 8 x 262144 x 2 (I, Q), full scale 32768, 8 consecutive pieces of 262144 samples (one block of 2 097 152 consecutive samples, taken 15 s after stream start), 122.88 MSPS, 3.2 GHz,
ORx1, ORx gain 0 dB. Tx: nr256 waveform from `nr_tm.NrTm(8).make_waveform(path, scale=0.25)` looped, Tx gain 0 dB. Recording rms 0.0487 (FS = 1), peak 0.163 (about -23.7 dBFS).
The first attempt of `snap.py` waited on a flow graph that never ends (looped source) and was killed by `timeout`; I checked TX.CTRL afterwards (ENABLE = 1 while no process ran), ran a normal 3 s Tx stream that closed cleanly
(ENABLE = 0), and the second snapshot run also ended with ENABLE = 0.

## State at the end of this part
(Superseded at the end of I7, see below: the LO was put back to 2.4 GHz.)

## I7. last run, d5717e8 (GUI no longer demodulates half-updated snapshots), nr256, Tx 0 dB, rms 0.25, 3.2 GHz, 300 s (`raw/I7_*`)
ORx 122.83 / 122.88 / 122.94 MS/s (min / mean / max after start-up), `sO` 0, FPGA overflows 0 -> 0, **tx_underflows 0 -> 0 (no step)**.
Slots at 300.3 s: 2422 checked / 453 ok (18.7 %) / 1969 bad / **0 lost**. BER 5.02e-6. evm_db -33.42, evm_med -33.42 (per-second min / median / max -33.48 / -33.43 / -33.38).
ORx level -26.3 dBFS, net bit rate 117.9 Mb/s (error-free slots only; gross 629.0 Mb/s). Threads mid-run in `raw/I7_*.top`.
Compared with I6 (600 s, b4ef204): lost 43 of 8001 -> 0 of 2422, BER 2.37e-4 -> 5.02e-6, same EVM; error-free share 20.0 % -> 18.7 % (a little lower than the expected 20-25 %).

## End of the round
* GUI closed, no kc705 process running. `TX.CTRL` read back: 0x00003004 = 0x00000000, ENABLE = 0.
* LO put back with LO_RETUNE (which 0, 2 400 000 000 Hz, flags 1): job id 3, `kc705ctl lo` reads 2400.000000 MHz, locked; calibration status words unchanged (`raw/I7_lo_back_2g4.out`).
