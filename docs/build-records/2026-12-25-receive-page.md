# 2026-12-25 Receive page (ORx + Rx1/Rx2 in one page)

Branch (development branch, not published here), base 5396635 plus the merge of RTL batch 1 and t14c (`origin/(development branch, not published here) at 943ee8d).

## Changes
- GUI: one "Receive" page (ORx path on top, Rx1/Rx2 paths below, ORx page style) with two switches "ORx ON" and "Rx ON". At most one is on, both off is allowed (Tx tracking cals can run, UG-1295 p96/p98). The inactive section is dimmed, settings stay. Only the active mode's rates are shown (JESD rate from `SYS.RATE_RX/RATE_ORX`, DECIM, host rate, stream MB/s). Two Rx slots grey out DECIM /1 and /2 (PCIe stream bandwidth, from the RTL thread's t14c test; capture works at all rates).
- GUI: one "Receive capture" page replaces ORx capture and Rx capture. Source follows `ORX.MODE`; channel combo is ORx, or Rx1+Rx2 / Rx1 / Rx2; two spectrum traces.
- `DeviceApi::receiveState()` and `setReceivePath(orx, rx)`: refuses while a stream runs, turns the other path off first, writes `ORX.MODE` and `ORX.CHAN_MASK`, then enables the wanted path. The Talise Rx enable (RX_ENABLE) may be refused on the ADRV9008-2; the host path still switches and a note says so.
- Sim model: `ORX.MODE`, `SYS.CAPS.NUM_RX`, `FEATURES.MULTI_RX`, two-slot decimation (`num_rx` arg, default 2), Rx mode with ORX.SRC=JESD gives zeros (no Rx link).
- Firmware (not compiled here, needs the board build): profile gets `rx_rate_hz` / `orx_rate_hz`; `kc705-cfgd` writes `SYS.RATE_RX` / `SYS.RATE_ORX` after profile load. Talise: `rxOutputRate_kHz` / `orxOutputRate_kHz` from `talInit`. No other firmware change; Rx enable stays "not supported" on this chip.
- Tx page: tracking checkboxes' tooltip says the cals run only while ORx and Rx are both off.
- Removed: old ADRV9009 preview Rx page and Rx capture tab. HB2 detector tap on the ORx path still sits after DC Offset (UG-1295 puts it at the RHB2 output): to fix.

## Expectations
- ctest 96/96 (new test `DeviceApi.ReceivePathSwitchesModeAndSlots`), GUI mock self-test PASSED, UI audit 0 offenders, Rx on → both off → ORx on works, two-slot capture and Rx2-only capture OK on the mock.
- On the board (t14c, FEATURES 0xFEFF): `SYS.RATE_RX/RATE_ORX` read 0 until the new firmware runs (page says "rate not reported"); Rx on works with ORX.SRC = ramp or Tx loopback, SRC = JESD gives zeros.

## Firmware check (2026-12-25)
`firmware/kc705-cfgd/scripts/check_host.sh` (host gcc, -Werror, linked against the real Talise API) passes with the `rx_rate_hz` / `orx_rate_hz` change, so `rxOutputRate_kHz` / `orxOutputRate_kHz` exist in the API. The ELF (`build_fw.tcl`) needs the XSA of the image on the board (t14c); not built yet, and no flashing is done from this thread without the author's go-ahead. Expectation when built and flashed: `SYS.RATE_ORX` reads 491520000, `SYS.RATE_RX` reads the Rx profile rate (0 on the ADRV9008-2 profile), the Receive page shows JESD rate, host rate and stream MB/s.

## Firmware ELF built (2026-12-25), NOT flashed
`xsct scripts/build_fw.tcl ~/kc705_builds/t14c/release/system_top.xsa` (XSA sha256 f95c2cee…665a, matches the t14c SHA256SUMS) finished and produced `build/kc705_cfgd.elf` (the "generate_app compile step failed as expected" lines are the script's normal output). Same version number as v1.7 plus the two `SYS.RATE_*` writes; no flash image (`build_boot.tcl`) made and nothing programmed. Flashing waits for the author.

## Board test 2026-12-25 (t14c 943ee8d, FEATURES 0xFEFF, NUM_RX=2, old firmware v1.7, no write to Tx power, no flash)
GUI `--attach-shots` on /dev/xdma0 (talise-config a4683f3): connect only, then Rx ON → two-slot ramp capture (ORX.SRC=1, Rx1+Rx2, 65536 samples) → Rx2-only capture → Rx off (both off) → ORx ON. All OK, UI audit 0 offenders. Chip refused Rx enable (no Rx fw bit): note shown, host path switched. Ramp spectrum shows the single tone at 0 Hz on both slots. Afterwards ORX.MODE 0, CHAN_MASK 1, ORX.SRC 0, ORX.CTRL idle, radio READY, JESD Tx/ORx linked, ORx on. SYS.RATE_RX/RATE_ORX read 0 (new firmware not flashed). Rx JESD level boxes show "no window yet" (meters tied off).
