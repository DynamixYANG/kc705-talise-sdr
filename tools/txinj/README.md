# Tx Injection test waveforms (DDR3 playback)

## Generate

```bash
python3 tools/txinj/gen_waveforms.py ~/work/tx-inj-waveforms
```

Needs numpy and scipy. About 370 MB, 26 files, `<name>.cf32` plus `<name>.json` (`sample_rate`, `channels`,
`samples` per channel, RMS / peak level). Modulated files peak at -1 dBFS, CW at -12 dBFS per tone.

| files | rate (MSPS) | TX.INTERP | content |
|---|---|---|---|
| `cw_10mhz`, `cw_2tone`, `cw_10mhz_tdd` | 491.52 | ×1 | CW +10 MHz; +40 / +41 MHz; CW gated 0.25 ms of 0.5 ms |
| `wcdma_tm1_fdd` | 61.44 | ×8 | TM1-like, 64 DPCH, RRC 0.22, scrambling code 0, one 10 ms frame |
| `wifi160_4096qam`, `..._tdd` | 245.76 | ×2 | EHT 160 MHz tone plan (2×996), 4096-QAM, continuous / four bursts in 2 ms |
| `nr20_*` | 61.44 | ×8 | 20 MHz, 51 RB, SCS 30 kHz, 10 ms |
| `nr100_*` | 122.88 | ×4 | 100 MHz, 273 RB |
| `nr2x100_*` | 491.52 | ×1 | two 100 MHz carriers at ±50 MHz |
| `2t_cw`, `2t_nr100_tm31a_256qam_tdd` | 491.52 / 122.88 | ×1 / ×4 | Tx1 + Tx2 interleaved, different signal on each |

NR names: `tm11_qpsk`, `tm31_64qam`, `tm31a_256qam`, each `fdd` and `tdd` (DDDDDDDSUU per 5 ms, S = 6 DL
symbols). WCDMA is FDD only.

These are stimuli, not conformance signals: no PDCCH / SSB / reference signals or coding in the NR files, no
coding and a simplified preamble in the Wi-Fi files. Do not use them for 3GPP / 802.11 EVM with a standard
demodulator.

## Play from talise-config

Tx Injection tab, DDR3 Waveform Playback: Browse (the sidecar sets rate and channels), Load, Play, Stop.
A file at 491.52 / 1, 2, 4 or 8 MSPS is accepted; Load and Play set `TX.INTERP`, which stays set after Stop
(a later host Tx stream sets its own rate).

Scripted, through the same widgets, with one screenshot playing and one stopped per file:

```bash
QT_QPA_PLATFORM=offscreen build/talise-config transport=pcie --txinj A.cf32,B.cf32 shots/
```

This starts transmitting without the confirmation dialog.

## Verify with the digital loopback

```bash
python3 tools/txinj/loopback_check.py ~/work/tx-inj-waveforms/*.cf32     # load over PCIe, play, capture, compare
python3 tools/txinj/loopback_check.py --loaded FILE.cf32                 # check what the GUI loaded
```

Nothing else may use `/dev/xdma0` meanwhile. One channel: `ORX.SRC`=2 (DAC words after `TX.INTERP`), compared
with the ideal interpolation of the int16 file. Two channels: there is only one ORx stream, so `ORX.SRC`=4
(played words before `TX.INTERP`, both channels).

Result on the board (bit 66c99bc, FW 08945ea, PCIe Gen2 x4, 2026-12-14): 26 of 26 pass, no engine errors, loop
playback stays running. ×1 files and two-channel files match sample for sample; interpolated files -65 to
-69 dB residual, gain error under 0.01 dB. With `ORX.SRC`=2 an interpolated capture is 3 DAC samples (6 ns)
early against the ideal interpolation; cause not looked into (matters for DPD alignment).

## FPGA DDS and Talise NCO (needs kc705-cfgd with `TX_SRC` / `TX_DDS` / `TX_NCO`, FW_FEATURES bits 5, 6)

**Firmware older than this (the v1.2 image in flash on 2026-12-14) sends zeros to the ADRV9008 after power-up**:
it never switches the TPL DAC data source from the TPL's DDS to dp_core, so DDR3 playback and H2C streams do
not reach RF. The loopback check above cannot see this (its tap is before the TPL).

```bash
python3 tools/txinj/dds_nco_check.py      # ORx leakage: DDR3 playback, DDS +/-17 MHz, NCO, on and off
```

On the board (2026-12-14, Tx1 attenuation 30 dB, RF not cabled): DDR3 -6 dBFS -48.4 dBFS at the ORx, DDS
-6 dBFS -47.9 / -48.1 dBFS, NCO -19.3 dBFS, all at the requested sign of frequency; nothing left after off.
The Tx NCO ignores the digital level (it is about 29 dB above a -6 dBFS tone) and is refused while the Tx
stream is enabled. The GUI's Play switches the source back to dp_core.

## Not covered

* The path after the digital loopback tap (TPL, JESD, ADRV9008, RF): the Tx ports are not cabled.
* `TX.INTERP` for two-channel files (they are compared before the interpolators).
* sc12 wire format, finite repeat counts other than 1-3, start at a TIME tick.
