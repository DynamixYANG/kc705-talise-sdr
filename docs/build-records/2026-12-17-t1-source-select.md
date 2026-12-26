# 2026-12-17 T1 per-channel Tx source, DDR fan-out, Tx sample power, interface detection

Approved by 作者 2026-12-17 20:43Z ("开始RTL修改，并行FW和gui修改"). Branch （开发分支，未随本 repo 发布）. No synthesis and no board change in this record: RTL is simulated (cocotb + Icarus) only; a bitstream needs 作者's go.

## RTL (fpga/rtl)
- New register `TX.SRC_SEL` (0x3034, rw, reset 0): bit n = Tx channel n takes the DDR module playback, 0 = host stream. Reset 0 keeps today's behaviour exactly (legacy path).
- New `SYS.FEATURES` bit 11 `TX_SRC_SEL` (build parameter, set only after verification on the board).
- New module `dp/iq_split.v`: when SRC_SEL != 0 it builds a 2-channel stream word from two 1-channel words (one per channel, each from the playback word or the host word), so a 1-channel DDR3 buffer feeds one or both Tx channels (copy), and the other channel can keep the host stream. Downstream (`iq_unpack`, `tx_interp`) then run with TX.CHAN_MASK forced to 11.
- Limits: in split mode the 4-sample alignment of timed starts is not guaranteed; in a mixed setup (one DDR, one host) software sets TX.CHAN_MASK to the host channel.

Expected: all existing cocotb tests unchanged (legacy path), new tests in `fpga/tb/test_iq_split.py` pass, `SRC_SEL` read/write test in `test_kc705_regs.py`.

## Firmware (firmware/kc705-cfgd)
- New RPC `TX_SAMPLE_POWER` (0x00B1, args none, reply tx1, tx2 as linear power, 32768 = 0 dBFS) from `TALISE_getTxSamplePower`; fw_features bit for it. Not flashed in this record.

## GUI (host/talise-config)
- Tx page Source dropdown wired (External / DDR module / FPGA DDS / Talise NCO) and gated on FEATURES.TX_SRC_SEL; Power boxes read TX_SAMPLE_POWER when the FW bit is present.
- Startup interface detection: PCIe, SFP and 1GbE controls grey out when the interface is not present or not connected.

Expected: ctest passes; mock back end screenshots; on the current board (no SRC_SEL bit, old firmware) the new controls stay grey with a badge.

## Update before synthesis (2026-12-17, the author approved the full flow: synthesis, flash, board test)

Changes since the first version of this record:
- Opcode of the new RPC is `TX_SAMPLE_POWER` 0x00B2 (0x00B1 is `TX_DDS`); fw_features bit 30; reply `measure_enabled, tx1_power, tx2_power`.
- RTL: `SYS.FEATURES` becomes 0x00000EFF (adds bit 11, set in `system_bd.tcl`), `iq_split.v` is in `dp_core_files.tcl`. The split enable and the effective Tx channel mask are registered once (static config, timing).
- Simulation (host PC, Icarus + cocotb): `test_iq_split` (both DDR copy, mixed, no data) and `test_dp_core::test_tx_src_sel` (a 1-channel DDR3 buffer reaches both Tx channels, or one channel with zeros on the other) pass. The full dp_core regression ran on this RTL state before the register-stage edit; see section "Simulation result" below.
- Timing: the last image (66c99bc) closed at WNS -0.003 ns with Slice 85 %, BRAM 86 %. Expected for this build: Slice +0.5 % (two 128-bit registers, one mux level), same BRAM. The flow, directives and the PCIe re-route hook are unchanged; WNS within a few tens of ps of zero is expected, a clean pass is not guaranteed. No other RTL changes were made so the timing risk stays local to `iq_split` and the `dac_src` mux.
- Build: `fpga/projects/kc705_adrv9008`, `system_project.tcl` flow, Vivado 2023.2 on the build machine (26 threads), then FW with `build_fw.tcl` / `build_boot.tcl`.
- Expected on the board: `SYS.FEATURES` reads 0x00000EFF; `TX.SRC_SEL` reads back what was written; with SRC_SEL = 0 the Tx behaviour is unchanged (`board_test.py` identity, pcie, firmware, cfg_readback, orx_stream pass as for 66c99bc); `TX_SAMPLE_POWER` answers after `PA_PROT_SET` enable; the GUI Source dropdown no longer shows the RTL badge.

## Build result and FW v1.7 (2026-12-18)

RTL 5be7b3f built on the host PC (the build machine session went offline; Vivado 2023.2, 8 threads, 2 h 20 min), copy in `~/work/bd3`, artifacts in `~/kc705_builds/5be7b3f-m910x/`.
* Full dp_core regression passed before the build (26 min, host PC).
* Final timing after the PCIe re-route hook: WNS **-0.002 ns, 1 endpoint** (`u_regs/netmask_reg[13]` to `u_regs/rd_mux_q_reg[13]`, pkt_clk, register read mux; 6 LUT levels), WHS +0.011, userclk1 WNS +0.015, no hold failures. Same class as 66c99bc (-0.003 ns, accepted). The register read mux grew by the new SRC_SEL entry; a later pipeline stage in `kc705_regs.v` would remove this path.
* Slice LUT 53 %. MD5: system_top.bit c70401709d7d00f1786b5477218ec5ea, system_top_bad_timing.xsa 67838a9c90242ac664bc996b36c8c4e1.

FW v1.7 (`KC705_FW_VERSION` 0x00010700): v1.6 plus `TX_SAMPLE_POWER` (0x00B2, fw_features bit 30). PMBus polling stays off. Built with `xsct scripts/build_fw.tcl` and `build_boot.tcl` against this XSA. Expected: the same boot image layout as v1.6; `CAPS_GET.fw_features` gains bit 30; `TX_SAMPLE_POWER` answers (measurement enable bit set by the GUI through `PA_PROT_SET`).

## Board bring-up (2026-12-18, host PC, bitstream 5be7b3f + FW v1.7)

Order: flash backup (`~/kc705_builds/5be7b3f-m910x/flash_backup.bin`, md5 in flash_backup.md5), GitHub release `board-5be7b3f-fw1.7` (rollback: release `board-66c99bc-fw1.6`), image programmed and verified, FPGA booted from flash, warm reboot of the host PC.

`tools/board-test/board_test.py --only identity,pcie,firmware,cfg_readback`:
| test | result |
|---|---|
| identity | PASS: FEATURES 0x00000EFF, CAPS 0x000112DF, FPGA_VERSION 0x00020000 |
| pcie | PASS: 5 GT/s x4 |
| firmware | FAIL as in v1.6: FW_FEATURES lacks the XADC / PMBus bits (PMBus polling is off on purpose); heartbeat and MON.SEQ move; fw_features 0x7FEAFF7F (bit 30 TX_POWER set) |
| cfg_readback | PASS: 258 MB/s |

`tools/board-test/t1_check.py` (new): PASS.
* `TX.SRC_SEL` reads back 0 / 1 / 2 / 3.
* 1-channel DDR3 buffer (cw_10mhz, ORX.SRC = 4 capture, 2 channels): SRC_SEL = 3 gives identical samples on both channels (rms 8230, tone +9.99 MHz); SRC_SEL = 1 only channel 0 (channel 1 exactly zero); SRC_SEL = 2 only channel 1; no burst engine errors.
* `TX_SAMPLE_POWER` with the -12 dBFS tone on both channels: -11.99 dBFS / -11.99 dBFS; idle and after stop: 0 (no signal).
New GUI (`talise-config`, `--attach-shots` on the board): Tx page shows Link up, profile interpolation chain, Power -12.0 dBFS on both channels while the tone plays, no RTL badge on Source; the Tx1 / Tx2 meter text was cut off and is shortened to the average dBFS.
Not tested here: the Source dropdown clicks and DDR Play through the GUI (the same register and RPC sequences were run by the script), mixed External + DDR with a live host stream, interface detection with the SFP / 1GbE cables present (PCIe case seen).

### More board tests (2026-12-18, same image)
* GUI path (`talise-config --txinj "src:ddr+ddr,<cw_10mhz.cf32>,power,..."`, new automation items `src:` and `power`): choosing DDR module on both Source boxes writes TX_SRC / TX.SRC_SEL (log OK), Load + Play through the Tx Injection page, the Tx page then shows Power -12.0 dBFS and the meters -12.0 dBFS on both channels; Tx1 = DDR module, Tx2 = External gives -12.0 dBFS on Tx1 and no signal on Tx2 (no host stream); both External: no signal. Play with no channel on DDR module is refused with a message.
* Mixed sources (`tools/board-test/t1_mixed.py`): Tx1 = DDR3 playback of cw_10mhz, Tx2 = 25 MHz tone from the host H2C stream (1 channel, TX.CHAN_MASK = 2), both started at the same device time, captured at ORX.SRC = 4: ch0 10 MHz (rms 8230), ch1 25 MHz (rms 7999), no Tx underflows / late / sequence errors, no burst errors. PASS.
* Interface detection: the first version looked at host network ports in the 1GbE fall-back subnet and reported 1GbE as up because the host's own LAN is in that subnet. It now sends the UDP discovery request to the broadcast address of every running port: on this bench it reads PCIe present, SFP+ absent, 1GbE absent (no board answered). The positive SFP+ / 1GbE case needs a cable and is not tested.
