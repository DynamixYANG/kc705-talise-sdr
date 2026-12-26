# RTL task book

Living list of RTL work for the KC705 + ADRV9008-2 design. Add new items at the end (next free `T<n>`), keep the status table at the top current, and never renumber. Older items R1 to R7 (burst_dma fix, SYS additions, CFG channel, 1GbE, PMBus, MON/DBG move, XADC) stay in `fpga_fw_handoff.md` (branch （开发分支，未随本 repo 发布）); this file only repeats their status.

Rules: contract v1.1 offsets never change (new registers bump the minor version, interface contract §0.3). No bitstream goes to the board without the author's go. Every RTL item needs a cocotb test before synthesis, and a build record before each synthesis (docs/build-records).

## Status

| # | Item | Needed by | State |
|---|---|---|---|
| T1 | Per-channel Tx source select (External / DDR3) | Tx page Source boxes | done and on the board (bitstream 6f2d70a3, merged to main 2026-12-19; TX.SRC_SEL, FEATURES bit 11; `t1_check.py` and `t1_mixed.py` pass) |
| T2 | Per-channel TX.INTERP | Tx page (low priority, GUI shows one shared block) | open, deferred |
| T3 | Loopback B shows no signal on the Tx meters | BIST loopback B | open, bug |
| T4 | `ORX.PKT_BYTES` limit 65504 | waterfall / Soapy ORx | open |
| T5 | Real-time C2H continuity at /2 | waterfall | open, investigation |
| T6 | PCIe link status register | GUI status bar | open, proposal |
| T7 | Independent Tx and RX DDR3 lanes (capture while Tx DDR plays) | Capture during Tx Injection | plan in review |
| T8 | New DDR3 map: 192 MiB Tx / ORx1 / ORx2 regions + stream rings | 2Rx, long waveforms | plan in review |
| T9 | Move Tx and ORx payload FIFOs from BRAM to DDR3 rings | BRAM for 2Rx | plan in review |
| T10 | Datapath registers without reset, fewer control sets (O2) | slice for 2Rx | audited 2026-12-20: own RTL has only ~2 k reset FFs (counters, accumulators, register defaults); the 56.7 k are inside IP (SmartConnect, XDMA, MIG, ADI). No RTL change; the gain comes from T9 / O11 and T26 |
| T11 | Narrow in-lane timestamps (16-bit relative, 64-bit only in headers) (O3) | dev_clk timing, 2Rx | deferred into T17: the lane interface (iq_pack / orx_decim / packetizer / capture) is rewritten there anyway |
| T12 | Config bus as shadow registers + one load pulse (O4) | dev_clk timing | RTL + cocotb done 2026-12-20 (cdc_shadow), not synthesised |
| T13 | pkt_clk merged into ui_clk 200 MHz (O6) | one CDC layer less | approved by the author 2026-12-20, not started |
| T14 | Keep XDMA x8 (the author: today's connector is x4 only, x8 later); pblock XDMA for userclk2 margin | x8 bandwidth for 2Rx | proposed |
| T15 | Keep 10G SFP (the author); shrink UDP / MAC FIFOs to the packet size | BRAM | proposed |
| T16 | Split dp_core (tx_path / rx_chan / ddr_hub / host_if / regs) + pblocks (O9) | 2Rx, timing | proposed |
| T17 | Generic rx_chan module, NUM_RX instances | 2Rx | proposed |
| T18 | Per-channel decimation (RX[n].DECIM) | 2Rx | proposed |
| T19 | Multi-stream packetizer (stream id, per-stream seq / counters) | 2Rx | header v2 RTL + cocotb done 2026-12-25 (docs/handover/protocol-v2-header.md, test vectors in docs/protocol.md); not synthesised, upgrade together with host + firmware |
| T20 | CAP1 capture + ORR1 ring as ddr_hub clients | 2Rx | not needed for one two-slot stream (the author Q03: same index and rate, one stream): the existing ring and capture region carry both slots (ORX.CHAN_MASK 11, tests test_orx_decim_two_slots, board-verified on t14c). A second ring/capture client is only needed for an independent concurrent stream (stream_id 1..15 reserved in header v2); not built |
| T21 | DBG meters and taps per Rx channel | 2Rx BIST | proposed |
| T22 | RX[n] register block, SYS.CAPS.NUM_RX, FEATURES bit | 2Rx | proposed |
| T23 | TDD Rx enable per channel | 2Rx TDD | proposed |
| T24 | ADRV9009 Rx JESD link (framer A L=2 M=4, 9.8304 Gb/s) + TPL, pin map per ADRV9009-W/PCBZ | 2Rx hardware | proposed, card = ADRV9009 (the author 2026-12-20) |
| T25 | Host side: Soapy 2 RX channels, GUI Rx page, BIST | 2Rx | proposed (host, not RTL) |
| T26 | Tx TPL DDS: polynomial type or own per-channel NCO (ADI CORDIC DDS = 13 k LUT, 15 k FF) (O10) | slice | adrv9008_bd.tcl set to DDS_TYPE 0 (polynomial), chosen by the author 2026-12-20; not synthesised |
| T27 | Time-shared DBG power-meter engine (5 meters = ~7 k LUT, 13 k FF, 36 DSP) (O12) | slice, 2Rx meters | RTL + cocotb done 2026-12-20 (pm_scan), not synthesised |
| T28 | ORx / Tx conservation counters + longest stall, one snapshot (external review M1, locates T5) | T5, 2Rx acceptance | RTL + cocotb done 2026-12-21: STAT block 0xE000 (rtl/dp/stat_core.v), `kc705ctl stat`; not synthesised |
| T29 | Static stream route modes Direct / Buffered / Capture / Playback with epoch; capture reuses the ring window instead of a second write | 2Rx DDR budget | proposed, spec first; with T9 |
| T30 | Configuration "applied" sequence number (follow-up of T12): host sees which config set is in effect | 2Rx, TDD switching | proposed |
| T33 | ORx input identity in header v2: ORX.INPUT (0x48, fw-written) latched at stream start into word1[31:28] (作者 2026-12-25 "加", after the ORx1/ORx2 switch question) | header v2 | RTL + cocotb in progress, with T19; not synthesised |
| T31 | Halfband reference model: float + integer model vs RTL sample by sample, passband / alias / image report per rate (V05) | filter acceptance | proposed, needs Q06 / Q07 |
| T32 | Continuous peak hold + clip counter per JESD port (ORx, Rx1, Rx2, Tx1, Tx2), not time-shared (the author Q13 2026-12-21) | Tx tests, ORx overload | RTL + cocotb done 2026-12-21 in the STAT block (per snapshot interval instead of clear-on-read); not synthesised |
| R1 | burst_dma read engine fix | Capture, Tx Injection | read engine in PR 8, write engine check and ABORT-during-LOAD test missing |
| R5 / R7 | PMBus, XADC | Monitor | open |
| R3 / R4 | CFG channel, 1GbE + DHCP | M3, M4 | open |

Status for R1 to R7 is copied from the 2026-12-13 backlog, not re-checked against bitstream 66c99bc.

## T1. Per-channel Tx source select

**Implemented (2026-12-17), on the board since 2026-12-19 (bitstream 6f2d70a3, timing WNS +0.052 ns).** New register `TX.SRC_SEL` (0x3034, bit n = Tx channel n takes the DDR module) and `SYS.FEATURES` bit 11. `fpga/rtl/dp/iq_split.v` builds the 2-channel stream word from two 1-channel words (playback or host stream per channel; both on the DDR module = copy). `SRC_SEL = 0` keeps the old behaviour. Mixed setup: the host stream must be 1-channel on the host channel (`TX.CHAN_MASK`). cocotb: `test_iq_split.py`, `test_dp_core.py::test_tx_src_sel`. Build record: `docs/build-records/2026-12-17-t1-source-select.md`. Limitation: in split mode timed starts are not 4-sample aligned. The design notes below are kept as written.

**Why.** The Tx page has one Source box per channel with External (Soapy / UHD host stream) or DDR module. Today both channels switch together.

**Concept (the author, 2026-12-17).** There is one DDR module (one waveform file, loaded and played on the Tx Injection page; it has no per-channel options there). Each Tx channel's Source on the Tx page chooses External or DDR module, so both channels can take the DDR module, or one takes it and the other an external stream. The module plays a 1 or 2 channel file. Decision (the author, 2026-12-17): a channel that selects the DDR module while the file has only one channel gets a copy of file channel 0, so with a 1-channel file and both channels on the DDR module both outputs carry the same data. The RTL must therefore be able to feed one playback channel to both Tx channels. The Tx page Source also offers FPGA DDS and Talise NCO per channel; those two need no RTL (TX_SRC per channel exists; the NCO is one Talise enable for both channels, see firmware).

**Now.** `fpga/rtl/kc705_dp_core.v` around line 600:

    dac_src = g_lb_host ? g_lb_host_word : b_play_active ? b_play_tdata : (tx_m_tvalid ? tx_m_tdata : 0)

One 128-bit word carries both channels ({ch1 t+1, ch0 t+1, ch1 t, ch0 t}). While DDR3 playback is active the host stream is held (`tx_m_tready = 0`) for both channels.

**Single-channel DDR module (the author, 2026-12-17).** The DDR module file is always one channel (cf32 on the host, sc16 in DDR3). Layout facts from `fpga/rtl/dp/iq_chan.v`: a 2-channel stream word is {ch1 t+1, ch0 t+1, ch1 t, ch0 t}; a 1-channel word is {s t+3, s t+2, s t+1, s t} of one channel, and `iq_unpack.place()` puts that channel on the Tx channel selected by `TX.CHAN_MASK` and leaves the other one zero. So a 1-channel DDR3 buffer already fits the existing word format; what is missing is the fan-out:
- DDR module on both channels: add a duplicate mode in `iq_unpack` (`place` returns {p[63:32], p[63:32], p[31:0], p[31:0]}), selected by a new bit, so one playback channel feeds both Tx channels.
- DDR module on one channel, external stream on the other: the two sources are separate 1-channel word streams, each placed on its own channel and merged (OR) on the bus, with their own pull strobes. Today `dac_src` is a single word selected for the whole bus.
- Both external: unchanged (2-channel or 1-channel host stream).
Playback timing: with 1-channel words the unpacker pulls every other clock (4-sample alignment on `time_now`), unchanged.

**Change.** A per-channel select that picks, for each channel half of the word, the playback word or the host word. Needed decisions:
1. Both streams are packed with `TX.CHAN_MASK` (util_upack2), so a channel that is only in the host stream or only in the playback stream must be placed in its own slot. Define which mask applies to which stream.
2. Backpressure: the host stream and playback have separate valid/ready; the unpacker pulls once for both channels. Either hold both until both are valid, or pad the missing channel with zeros.
3. Timestamps: the burst engine and host packets keep device ticks; check that mixed mode does not break the Tx `LATE` and `UNDERFLOWS` counters.

**Registers (proposal, minor version bump).** `TX.SRC_SEL` (new, offset after `INTERP` 0x30, e.g. 0x34): bit n = channel n takes DDR3 playback, 0 = host stream. Reset 0. `SYS.FEATURES` new bit (next free) = per-channel source select present. GUI enables the Source dropdown from that bit.

**Acceptance (cocotb).** Ch0 host + ch1 DDR3, and the reverse; both host; both DDR3 (same as today); switching while idle; a late packet on one channel; counters `UNDERFLOWS`, `LATE`, `SEQ_ERRS` unchanged for the all-host and all-DDR3 cases. Board: tone from Soapy on Tx1 while a DDR3 waveform plays on Tx2; read the two TX meters (DBG 2 and 3).

## T2. Per-channel TX.INTERP

**Now.** One interpolator and one register `TX.INTERP.LOG2` (0x30). Host sample k of a burst is at `ts + k * 2^LOG2`; packet headers and the timestamp math assume one rate.

**Decision (the author, 2026-12-17).** Keep one shared block for now (GUI shows a single dropdown). This item stays open only to record the requirement. If it is ever needed: a second halfband chain, two rate fields in the packet header, and a rule for mixed rates in one Tx stream. Not recommended before T1.

## T3. Loopback B shows no signal

**Symptom (board, 2026-12-15, bitstream 66c99bc, FW v1.6).** `DBG.LB_CTRL.TX_SRC = 2` (loopback B: ORx after `ORX.DECIM` into the `TX.INTERP` input, `LB_GAIN` 0.1) with the documented preconditions (`TX.INTERP` = `ORX.DECIM` = 0, `TX.CHAN_MASK` = 1): `LB_STATUS` reads ACTIVE, no UNDERRUN, but meters 2, 3 (TX1_JESD, TX2_JESD) and 4 (TX_HOST) stay silent. Also with `ORX.CTRL.ENABLE` set and with `TX.CTRL.ENABLE` set. Loopbacks A, C and D work on the same board, so the ORx source is alive (ORX_JESD meter -28.7 dBFS with the Tx tone).

**Where to look.** `kc705_dp_core.v` around lines 600 to 618: `g_lb_host` replaces `dac_src`; `txh_take` and `up_ready` gate the meters; `dbg` module outputs `lb_host_word`, `lb_host_pull`, `lb_status`. Questions:
1. Is `lb_host_pull` (= `up_ready`) ever high with `TX.CTRL.ENABLE = 0`? The meters may only count while the Tx engine runs.
2. Is `g_lb_host_word` valid (ORx words after the decimator) when the ORx stream engine is stopped? Loopback A takes ORx JESD directly and does not need the stream engine.
3. Does the ACTIVE state in `lb_status` depend on `lb_host_pull`?

**Repro.** `build/tcfg-dbg-check` in this repo (host/talise-config/tools/dbg_check.cpp), results in `docs/build-records/2026-12-15-dbg-board-check.md`; a cocotb test for loopback B with the real `dbg` module is the first step.

**Acceptance.** cocotb: loopback B with a tone on the ORx input shows the same tone level (× `LB_GAIN`) on meters 4, 2 and 3, for both Tx channels and for `TX.INTERP` = `ORX.DECIM` = 0 and 1. Board: `tcfg-dbg-check` loopback B passes.

## T4. `ORX.PKT_BYTES` limit

**Now.** `{w_data[31:4], 4'd0}` only aligns to 16 bytes; 65536 is accepted. Header plus payload must fit one 64 KB XDMA C2H descriptor, so the limit is 65504 (regmap).

**Change.** Clamp to 65504 on write, or set a configuration error bit in `ORX.STATUS`.

**Acceptance.** cocotb writes 65536, 65520, 65504, 0: read-back value and the first packet length match the rule. The waterfall default (65536) must also be lowered to 65504 on the host side; not done yet.

## T5. Real-time C2H continuity at /2

**Symptom.** The GUI waterfall at /2 (about 983 MB/s on the PCIe side) still shows discontinuities and `ORX.OVERFLOWS`.

**Plan.** Find the bottleneck before changing anything: read `ORX.FIFO_HWM`, `ORX.LOST_SAMPS`, `XPORT.C2H_HWM` during a 10 minute run; check the PCIe link speed first (the bench once fell to Gen1 x4, see T6). Proposal: a read-only, never-cleared counter `ORX.OVF_TOTAL` (offset to be chosen, minor version bump), because other tools clear `ORX.OVERFLOWS` by writing it.

**Acceptance.** 10 minutes at /2: `ORX.OVERFLOWS` delta 0 and zero sequence gaps in `orx_drain`; if not achievable, record the highest stable rate and the location of the bottleneck.

## T6. PCIe link status register

**Why.** The GUI cannot see a PCIe downgrade (Gen2 to Gen1 x4) and the waterfall then loses samples.

**Change (proposal, not in contract v1.1).** `SYS.PCIE_LINK` (read-only): negotiated speed, width, LTSSM state, `user_lnk_up`, counters for link-down events and speed changes, synchronised into the register clock. `SYS.FEATURES` bit 10 = present.

**Acceptance.** Agrees with `lspci -vv` `LnkSta` and `kc705ctl link` in Gen2 and in a forced Gen1 state.

## T7. Independent Tx and RX DDR3 lanes

**Why.** the author 2026-12-19: ORx Capture does not work while Tx DDR injection plays. **Now.** One FSM / one read DMA / one write DMA in `burst_engine.v`; ARM and READBACK only in `B_IDLE`. **Change.** Split into a TX lane (load, play) and an RX lane (capture, readback) behind one `ddr_hub`, new `BURST.CTRL` bits ARM_TX / ARM_RX / ABORT_TX / ABORT_RX, per-lane status, `SYS.FEATURES` bit (next free); the old combined ARM keeps its aligned start. **Acceptance.** Section 8 test 1 of [ddr3-rework-plan.md](ddr3-rework-plan.md); board: loop playback plus repeated GUI captures with no errors.

## T8. New DDR3 map

192 MiB TXW, CAP0, CAP1, then rings 64 + 64 (Tx) and 128 + 128 (ORx1 + reserved 2Rx twin) MiB; bounds check on `TX_BASE` / `ORX_BASE` + length (BURST error bit). Details and capacity table in [ddr3-rework-plan.md](ddr3-rework-plan.md) sections 2 and 3. **Acceptance.** A 100 ms single-channel 491.52 MSPS file loads, plays, and reads back; out-of-range base is rejected.

## T9. Tx / ORx payload FIFOs into DDR3 rings

Tx FIFO 256 KB and ORx packetizer FIFO 512 KB become 16 to 32 KB staging plus DDR rings through `ddr_hub`; credits count free ring space; expected saving about 150 RAMB36. Plan, budget and risks: [ddr3-rework-plan.md](ddr3-rework-plan.md) sections 4 to 7. **Acceptance.** Section 8 test 3; BRAM below 60 %; 10 min at the PCIe limit with 0 overflow / underflow.

## T10 to T27. Architecture clean-up and 2Rx (proposed 2026-12-20)

**Why.** Build T7 (7108aa8): Slice 91.2 %, BRAM 90.1 %, WNS -0.139 ns; the failing paths are the full flags of the 512 KB ORx and 256 KB Tx payload FIFOs fanning out to their BRAM enables, plus the new RX-lane 512-bit downsizer enables. LUT is only 56.8 %: the DDR SmartConnect, the ADI Tx TPL DDS and the DBG meters take 37 k LUT / 52 k FF, and there are 4,516 control sets (56.7 k FFs actually use a synchronous reset, 97 k a clock enable), so slices are poorly packed. 2Rx needs a second decimator, packetizer stream, meters and two more DDR clients, which do not fit today.

**Plan.** Review with diagrams, resource and timing data, ordering and estimates: [fpga-architecture-review.md](fpga-architecture-review.md) (page with the full diagrams: fpga-architecture-review.html). T10 to T16 are clean-ups without new functions (O2 to O9); T17 to T25 are the 2Rx items. Nothing is implemented; the author decided 2026-12-20 that 2Rx means the future ADRV9009 card; on the ADRV9008-2 the 2-channel structure is verified with digital sources only. Decisions 2026-12-20: O6 yes; XDMA stays x8; 10G SFP stays. the author still approves the plan before any work starts.

**Acceptance.** Per item in the review; every synthesis must close with all slacks positive (WNS, TNS, WHS, THS).

### T10, T11, T12, T26, T27 status (2026-12-20)

- **T12 (done in RTL).** `cdc_shadow` (rtl/common/cdc.v) replaces the 2-flop `cdc_bits` bus + replicated `cfg_q` for the pkt -> dev configuration, and the 12 `cdc_pulse` commands plus both enables ride in the same shadow as toggles. The dev domain loads the whole set at once (handshake refresh about every 8 dev clocks), so a command can no longer overtake a setting written before it, and no ASYNC_REG flop drives the dev domain. Same for the DBG configuration and GPMON clear. Saves one register stage of the ~1,000-bit bus (about 1,000 FFs). Latency of a setting change: about 8 to 16 dev clocks (was 3). Tests: test_cdc_shadow.py (coherence, ordering, settle) + full test_dp_core.py.
- **T27 (done in RTL).** `pm_scan` (rtl/dbg/pm_scan.v): one pm_meter engine (NS = 4) measures the 5 taps in turn, one window each (flush 8 clocks between taps, a tap with no valid word for 64 clocks is skipped, a stalled window is abandoned after 2^(LOG2N+6) clocks). Register layout unchanged. **Meter points (the author 2026-12-20): only the JESD ports**: 0 ORX_JESD, 1 RX1_JESD, 2 TX1_JESD, 3 TX2_JESD, 4 RX2_JESD; the host-side meters ORX_HOST / TX_HOST are gone, Rx1/Rx2 are tied off until T24 (skipped by the scan), all taps are 2 samples per word so the engine is NS = 2. Host follow-up: GUI Tx page "host" level and ORx page "host" level (they read meters 4 / 1), Dbg.cpp names, MainWindow labels, dbg_check host-meter checks; BIST H4 (interp / decim rejection) dropped (the author 2026-12-20). **Behaviour change for the host:** each meter now updates once per scan round (about 5 windows) instead of once per window, and SEQ advances once per round. At LOG2N = 10 a round is about 21 us. The GUI reads the latest result, so nothing breaks; a GUI that waits for SEQ to change waits up to one round. Tests: test_pm_scan.py, test_dp_core.py test_dbg_power_meters (waits lengthened).
- **T26 (proposed setting in place).** adrv9008_bd.tcl sets the Tx TPL `DDS_TYPE` to 0 (polynomial). Bit-model of ad_dds_sine: worst spur -62.6 dBc on a single tone (CORDIC 16-bit: about -90 dBc), below the Tx analog image (-54 to -61 dBc). Same registers, so firmware and GUI are unchanged. the author chose polynomial on 2026-12-20.
- **T10 (audited, no change).** Our RTL has only about 2 k FFs with a synchronous reset, and those are needed (counters, accumulators, register defaults); the Forencich FIFOs reset only pointers. The 56.7 k reset FFs are in IP blocks, so the gain comes from replacing the DDR SmartConnect (T9 / O11) and the DDS (T26).
- **T11 (deferred to T17).** Narrow timestamps change iq_pack, orx_decim, the packetizer and the capture paths, which T17 (generic rx_chan) rewrites; doing it twice is wasted work and risk.

### T28 / T32 STAT block (2026-12-21)

New register block STAT at 0xE000 (docs/regmap/regmap.yaml). `CTRL.SNAP` freezes every counter at once in the three clock domains (device, packet, XDMA); `SNAP_SEQ` shows when all three latched. Counters: ORx words taken into packetizer slots and kept (dropped = difference), packetizer packets, C2H packets / beats / longest stall, H2C packets / beats, host-stream Tx words to the DAC. Per JESD port (0 ORX, 1 RX1, 2 TX1, 3 TX2, 4 RX2): peak max(|I|,|Q|) and clip count over every sample since the previous SNAP (threshold DBG.PM_CLIP). Host: `kc705ctl stat [--clear]`. GUI follow-up: show peaks / clips per port. T5 procedure: ORX.SRC = 1 ramp, run 10 min, stop, `kc705ctl stat`; IN - KEPT = loss before the FIFO, PZ_PKTS vs C2H_PKTS = loss between FIFO and XDMA, host sequence gaps vs C2H_PKTS = loss on the host side.

### External review (2026-12-20)

The external review *KC705 双路接收与收发数据通路评审* and the M0 check against the code are answered in [2rx-external-review-response.md](2rx-external-review-response.md): code facts with file:line, bandwidth budget per host link and DDR direction, M0–M5 mapped to T numbers, new items T28–T31. Also: T13 must widen the host stream crossing to 256 bit (128 bit × 200 MHz = 3.2 GB/s is below future Gen2 ×8).

## How to add an item

Copy a section, use the next `T<n>`, fill **Why / Now / Change / Registers / Acceptance**, add a row to the status table, commit on a branch and push. Link the GUI or firmware item that needs it.


### T20, T21, T23 (2026-12-25): covered by the two-slot stream, rest waits for the Rx links
the author's answer Q03 (same sample index and rate for both Rx) made the 2Rx stream one stream with two interleaved slots, so:
- **T20 (CAP1 / ORR1):** no second capture region or ring is needed. Both Rx slots go through the one capture (ARM_RX / READBACK_RX with ORX.CHAN_MASK = 3) and the one ORx ring. Verified on board t14c: two-slot capture and readback at /1 to /8, ramp slots equal, Tx loopback slot 0 only. CAP1 stays reserved in the DDR map.
- **T21 (DBG per port):** the power meters already sit at all five JESD ports (T27, Rx1 / Rx2 read 0 until T24) and STAT (T28 / T32) counts peak and clip per port; DBG capture taps use the same stream. Nothing more can be checked without the Rx links.
- **T23 (TDD per Rx):** `tdd_ctrl` only drives the TDD pins (`tx_win` / `orx_win` are not connected to the streams), so a per-Rx enable is a pin question: with the ADRV9009 card (T24) per-Rx enable pins and windows are added to `tdd_ctrl` and the TDD register block. Nothing to verify before the card exists.
Remaining 2Rx items: T19 (multi-stream header, contract major bump, after GUI / firmware use MODE and the rates), T24 / T25 (ADRV9009 card, host).
