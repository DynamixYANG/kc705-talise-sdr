# Soapy kc705, second board round, 2026-12-26 (branch 5eb11e4)

Host host PC (i7-6700), GR 3.10.1.1, module built from 5eb11e4 and loaded as the renamed `kc7x5` copy; host tests 83/83 passed (ctest).
2.4 GHz, Tx -> 20 dB attenuator -> ORx1, ORx gain 0 dB, 122.88 MSPS, Tx gain -10 dB unless stated (the author's card: up to 0 dB).
No reboot / power cycle / sudo. Logs and screenshots in `raw/`. FPGA counters are cumulative since power-up
(`orx_overflows` was already 2 364 328 before the run from earlier rounds), so only differences count.

## 3. ORx only, gr-soapy -> null sink, 30 s of samples (`raw/null122.*`)
`sO` count **0** (was 7515 in round 1). Threads: source 40 %, head 20 %, null_sink 13 %. Wall time 40.35 s including about 10 s start-up.

## 4. GUI, 122.88 MSPS, Tx -10 dB, 60 s (`raw/g_*_m10.*`; ORx rate after the first 12 s)
| wave | ORx MS/s min / mean / max | `sO` in stdout | FPGA orx_overflows (during run) | FPGA tx_underflows | packets/slots checked / ok / bad / lost | BER | EVM | ORx level |
|---|---|---|---|---|---|---|---|---|
| nr256 | 122.16 / 122.88 / 123.41 | 0 | 0 | 12 | 651 / 0 / 651 / 0 | 0.0170 | -24.97 dB | -28.6 dBFS |
| nr1024 | 122.02 / 122.88 / 123.72 | 0 | 0 | 18 | 659 / 0 / 659 / 0 | 0.0677 | -24.97 dB | -28.6 dBFS |
| ofdm | 122.41 / 122.86 / 123.16 | 3 | 54 | 21 | 6045 / 0 / 5683 / 362 | 0.310 | -29.0 dB | -28.7 dBFS |

(`orx_overflows` / `tx_underflows` are the last log line of each run; the counters start at the value at GUI start, the GUI log shows them as given.)
`top -H` mid-run (`raw/g_*_m10.top`): no thread at 100 %; the Python/Qt main thread 53 %, source 33 %, sink 33 %, stream_to_vector 20-27 %.
The 122.88 ORx rate is now real time (round 1: 105 MS/s mean with 112 604 `sO`).

## 5. nr1024, Tx gain up, 20 s each (`raw/g_nr1024_g*.*`)
| Tx gain | EVM (mid-run / end) | BER | ORx level | `sO` | FPGA orx_overflows | FPGA tx_underflows |
|---|---|---|---|---|---|---|
| -10 dB | -25.0 | 0.068 | -28.6 | 0 | 0 | 18 (60 s) |
| -5 dB | -29.8 / -29.8 | 0.020-0.021 | -27.4 | 1 | 41 | 8 |
| 0 dB | -30.4 / -34.6 | 0.0029-0.0035 | -25.2 | 0 | 0 | 10 |
EVM improves with gain at every step (no sign of compression up to 0 dB). Needed for no bit errors: about -41 dB for 1024-QAM,
-36 dB for 256-QAM; the best seen is -34.6 dB, so no slot decoded error-free (ok = 0 everywhere).

## 6. Isolation (no GUI sinks)
* Tx only, Python Soapy, CF32 tone, 30 s (`raw/tx_only122.out`): 123.03 MS/s, 0 errors, FPGA tx_underflows 0 -> 0. Thread: one Python thread 27 %.
* Tx + ORx together, Python Soapy loops, 30 s (`raw/bench_txrx122.out`): ORx 122.885 MS/s (ratio 1.00004), 0 overflow returns,
  FPGA orx_overflows 2364328 -> 2364328, tx_underflows 0 -> 0; tone at +0.9975 MHz, 74.5 dB above the median floor, rms 0.0496.
  Odd: the Tx loop reports 5.007e9 samples written in 30 s (167 MS/s); I did not investigate whether the driver buffers or drops.
So the driver paths are clean at 122.88 MSPS; the few overflow / underflow events appear only inside the full GUI flowgraph (file_source -> sink and
the Qt / worker threads sharing the PC), 12-21 Tx underflows per minute (about 1 every 3-5 s), `ofdm` also 54 FPGA overflows. Not isolated further.

## Not done / open
* No slot or packet decoded error-free; the EVM floor of the link at Tx 0 dB is about -35 dB. Did not try other frequencies / attenuators (not covered).
* Cause of the residual EVM (SNR of the bench link, DC spike handling, Tx/ORx nonlinearity) is not isolated.
* GUI run at Tx 0 dB for 60 s and nr256 at -5/0 dB were not run.

---
# Third batch (476fd7b; same permission: 2.4 GHz, 20 dB, 122.88 MSPS, Tx <= 0 dB, `--rms` default 0.2)

## A. nr256, Tx 0 dB, 60 s GUI (`raw/A_nr256_g0.*`)
ORx 122.68 / 122.89 / 123.09 MS/s (min / mean / max after start-up), `sO` 0, FPGA orx_overflows 0, tx_underflows 16 in 60 s (7 at t=15.9, 11 at t=30.8, 16 at t=60.8).
Slots checked / ok / bad / lost at t=60.8: 654 / 69 / 585 / 0 (10.6 % error-free). BER 1.05e-3, evm_db -34.57, evm_med -34.25 (-34.28 and -34.54 earlier), ORx level -25.2 dBFS.
So 256-QAM is not error-free at -34.6 dB here; 69 of 654 slots are.

## B. Tx underflows, nr256, Tx -10 dB, 30 s each (`raw/B_*.jsonl`; the GUI log is one line per second)
| run | underflow increments during the run | times (s after GUI start) of the steps (+n) | FPGA overflow increments |
|---|---|---|---|
| default | +24 | 3.8 (+1), 4.8 (+2), 5.8 (+1), 19.8 (+1), 20.8 (+13), 21.8 (+2), 22.8 (+1), 28.8 (+2), 30.8 (+1) | 0 |
| `--no-txspec` | +4 | 2.1 (+1), 4.2 (+2), 20.2 (+1) | 0 |
| `--no-rt` | +14 | 26.1 (+14) | 0 |
| both | 0 | none | 0 |
The counters are cumulative; the number counted is the difference to the first log line of the run. Both options together gave a run without a single underflow, each one
alone only reduced them. The step of 13-14 in one second (20.8 default, 26.1 no-rt) looks like one longer stall, not 13 separate ones.

## C. ORx only (no Tx stream), 20 pieces of 262144 samples over 10.5 s, 122.88 MSPS, centre 2400 MHz (`orx_pieces.py`, `raw/orx_pieces.png`, `.npy`)
Overflow returns 0. Welch PSD per piece, DC mean removed, compared with the median of the 20.
* Whole-band power (|f| > 1.5 MHz): median -142.4 dB, 17 pieces within 0.2 dB of it, but **pieces 1, 10, 18 are +6.4 to +7.2 dB** and piece 0 / 9 / 11 slightly above.
* The excess is a **hump about 15-20 MHz wide at +25 ... +38 MHz (about 2425-2438 MHz, centred near 2431-2432)**, up to +19..20 dB over the median, in 3 of 20 pieces; bursts of similar
  shape in band at 2432 (max-median 14.2 dB) and 2437 (14.6 dB); 2412 (+12 MHz) band: 0.5 dB, no hump. A narrow 12 dB peak at +26 MHz in piece 11, a narrow +6.5 dB line at +2 MHz in
  piece 10, and a 13 dB hump at +54..58 MHz in piece 18 (about 2456; edge of the band).
* This is consistent with WiFi traffic on 2.4 GHz channels around 5-6 picked up by the ORx antenna (Tx is off). The share, 3-4 of 20 pieces (15-20 %), is of the size of the
  one-in-four EVM snapshots seen in the GUI. I did not prove that the EVM steps coincide with these bursts.
* ORx gain read back, nothing changed: Soapy `getGain(RX)` = 0.0 dB; `kc705ctl orx-gain 0`: index 255 (+0.0 dB); register MON.ORX_GAIN (0x0000A068) = 0x000000ff.

## D. Tx count in `soapy_bench.py`
Yes: the Tx thread starts and writes before `activateStream(rx)` returns, and that call takes about 10 s with the stream running: `soapy_bench_timed.py` printed
`activateStream(rx) took 10.51 s; tx samples written before it returned: 1332346880` (= 10.8 s at 122.88 MSPS). The 5.007e9 count in `bench_txrx122` is
122.88 MSPS for about 40.75 s = 30 s + 10.75 s; it is not 167 MS/s and nothing was dropped (the earlier remark in the round-2 report was wrong).

Not done in this batch: no nr1024 / ofdm repeats, no higher `--rms`, no frequency change. GUI closed and Tx off at the end (no kc705 process running).

---
# Fourth batch (b4ef204; 2.4 GHz, 20 dB, 122.88 MSPS, Tx 0 dB, `--rms` default, no realtime priority)
Mid-run `top` (`raw/E_*.topall`, `raw/F_*.topall`): GUI main process 225-237 % of a core, kernel thread `cmpl_status_th1` (XDMA completion) 87-94 %, the demodulation worker (nice 5) 75-81 %; nothing else heavy (only `missioncenter` 6 % before the run).

## E. nr256, Tx 0 dB, 120 s (`raw/E_nr256_g0.*`, per-subcarrier errors in `raw/E_nr256_g0.jsonl.npz`)
ORx 122.82 / 122.89 / 122.93 MS/s (min / mean / max after start-up), `sO` 0. FPGA tx_underflows 0 -> 0 (no step), orx_overflows 0 -> 0.
Slots checked / ok / bad / lost: 1591 / 204 / 1381 / 6 (12.8 % error-free). BER 1.53e-3, evm_db at the end -33.59, evm_med -34.55 (per-second evm_db min / median / max: -34.63 / -34.55 / -1.48).
ORx level -25.2 dBFS.

## F. nr1024, Tx 0 dB, 60 s (`raw/F_nr1024_g0.*`, `raw/F_nr1024_g0.jsonl.npz`)
ORx 122.84 / 122.88 / 122.94 MS/s, `sO` 0. FPGA tx_underflows 6 -> 6 (no step during the run), orx_overflows 0 -> 0.
Slots 841 / 0 ok / 837 bad / 4 lost. BER 3.27e-3, evm_db -34.52, evm_med -34.48 (min / median / max -34.60 / -34.51 / -25.76), ORx level -25.2 dBFS.
