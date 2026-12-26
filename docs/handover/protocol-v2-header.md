# Data packet header v2 (T19), draft 2026-12-25

Status: RTL and simulation only. Not synthesised, not flashed. Nothing changes on the board until GUI, firmware and
host libraries are ready to upgrade together (the author Q14: all upgrade together, no compatibility layer).

## What changes

Header size (32 bytes), payload alignment, word order and every existing field stay where they are. The header version
and the protocol major version change, and fields that were reserved are used.

| Word | Bits | v1 | v2 |
|---|---|---|---|
| 0 | 15:0 | version 0x0001 | **version 0x0002** |
| 1 | 31:28 | reserved 0 | **orx_input**: which ORx input the stream comes from (0 ORx1, 1 ORx2); only for source = 0, always 0 for source = 1 (Rx) and for Tx / credit packets |
| 1 | 27:24 | reserved 0 | **source**: 0 ORx stream (ORX.MODE = 0), 1 Rx stream (ORX.MODE = 1) |
| 1 | 23:20 | reserved 0 | **stream_id**: 0 now (the one stream); 1..15 reserved for a second concurrent stream |
| 6 | 15:0 | credit low (TX_CREDIT), 0 otherwise | ORx / Rx data: **stride**, ticks between consecutive samples of a slot (1 << ORX.DECIM) |
| 6 | 31:16 | 0 | ORx / Rx data: **epoch**, +1 at every stream start and every FLUSH (wraps) |
| 7 | 31:0 | reserved 0 | ORx / Rx data: **lost**, samples per slot dropped since the previous packet that was sent (saturates; 0 if none). DISCONT stays set whenever lost != 0 |

TX_CREDIT packets keep `credit` in word 6 bits 31:0 as before (stride / epoch apply to type 0 only). Tx data packets
(type 1) carry source = 0, stream_id = 0 and words 6 / 7 = 0; the FPGA checks magic, version 2, type, length.

`chan_mask` already says how many slots a packet has (3 = Rx1 and Rx2 interleaved per sample time, one stream, same
index and rate, the author Q03). `timestamp` stays the tick count of the first sample; sample k of a slot is at
`timestamp + k * stride`.

## Registers

* `SYS.PROTO_VERSION` 0x00010000 -> **0x00020000**. `SYS.CONTRACT_VERSION` 0x00010001 -> **0x00020000**.
  Hosts that insist on a matching major version refuse an image with the other major, so an old GUI cannot open a v2 image.
* `SYS.FEATURES` bit 16 (bit 8 is ETH1G_DHCP) = **HDR_V2**, set in a v2 image, so a host can tell before it parses packets.
* New **`ORX.INPUT`** (ORX block offset 0x48, rw, reset 0, bits 3:0): the ORx input the firmware selected in the Talise (0 ORx1, 1 ORx2). Firmware writes it after each ORx input switch; the FPGA does not know the Talise state. Latched at stream start into header word1[31:28] when ORX.MODE = 0 (header carries 0 in Rx mode). Switch procedure: stop stream, switch input, write ORX.INPUT, start; no change in mid-stream (作者 2026-12-25 "加").
* Otherwise the ORX / TX registers and addresses do not change.

## Rules (from the GUI review, 2026-12-25)

* `lost` counts samples per slot, a 32-bit counter that saturates at 0xFFFFFFFF (no wrap); it is reported in the next packet that
  is sent and then cleared. DISCONT is set whenever `lost` != 0.
* `epoch` goes up only at a stream start and at ORX.CTRL.FLUSH; a mode switch needs a stop and a start anyway, so it is covered.
* `source` is the ORX.MODE value latched when the stream starts, not the live register.
* The host accepts version 2 only and refuses version 1 with a clear error (and the reverse for an old host on a v2 image, by
  PROTO_VERSION major).
* **Firmware order:** kc705-cfgd branches on `SYS.CONTRACT_VERSION >> 16` (rpc_server.c) and has `KC705_CONTRACT_VERSION` in
  management.h; both become 2. An old firmware on a v2 image takes the wrong branch, so the v2 firmware must be flashed first or
  together with the v2 image. Do not flash the v2 image alone.
* Test vectors (hex headers for an ORx data packet with lost != 0, a TX_CREDIT packet and a Tx data packet) go into
  docs/protocol.md with the RTL; the host tests use the same bytes.

## Host work to upgrade (one change set)

* libkc705 / kc705ctl / soapy module: version constant 2, accept the new fields, decode `source`, `stride`, `epoch`, `lost`;
  Tx packets built with version 2.
* kc705-cfgd firmware: PROTO / CONTRACT constants (it builds no data packets).
* GUI: show `lost` and `epoch` (gap accounting uses `lost` instead of only DISCONT); nothing else.
* Python model `fpga/tb/kc705model.py` and the cocotb tests follow the same header builder.

## RTL touched

`orx_packetizer` (header words, lost counter per drop, epoch counter, source / stride from the engine configuration),
`tx_engine` (header check), `credit_gen` (version), `kc705_regs` (PROTO / CONTRACT reset values), `regmap.yaml` (FEATURES bit 16),
docs/protocol.md.
