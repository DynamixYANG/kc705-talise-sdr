# Board test of the DBG GUI features (record before compile)

Asked by 作者 on 2026-12-15 14:03Z ("上板测试"). Bench: Tx cabled to ORx through a 20 dB attenuator (作者, 12:41Z), Tx1 DSA 20 dB, Tx2 30 dB. Bitstream 66c99bc, FW v1.6, radio up. No INIT, no flash, no FPGA load, no reset.

## Change
New tool `tcfg-dbg-check` (host/talise-config/tools/dbg_check.cpp, same core/Dbg code as the GUI). It drives a Tx1 DDS tone at -20 dBFS, 1 MHz, reads the 5 meters, compares the ORx meter with a tap-0 capture, compares tap 1 with tap 0, checks the tap 6 ramp, runs loopbacks A and B at gain 0.1 (5 s limit), checks the loopback timeout, and loopbacks C / D through ORX.SRC. It restores TX_SRC, DDS, TX.CHAN_MASK, ORX.SRC, LB_CTRL and CAP_CTRL at the end.

## Expected
Tx1 meter about -23 dBFS with the tone. ORx meter and the capture agree within 1.5 dB. Tap 1 = tap 0. Ramp steps clean. Loopbacks A and B report ACTIVE, B without UNDERRUN, A shows a latency. After the 2 s timeout LB_STATUS.EXPIRED is set and ACTIVE is clear. Tx stays at the cabled attenuation: no change to DSA settings.

## Results on the board (2026-12-15 16:1x local, bitstream 66c99bc, FW v1.6, `tcfg-dbg-check`)
| Check | Result |
|---|---|
| DBG block id 0x44420001, CAPS 0x112DF | PASS |
| Tx1 and TX_HOST meters with a -20 dBFS burst tone | PASS, both read -20.0 dBFS (peak -20.0) |
| ORx meter against a tap-0 capture | PASS, -28.67 against -28.66 dBFS |
| Tap 1 against tap 0 (ORX.SRC = 0) | PASS, gain 0.00 dB, delay 0, correlation 1.000 |
| Tap 6 ramp | PASS, 0 bad steps of 4096 |
| Loopback A, gain 0.1 | PASS, ACTIVE, latency 20 ticks, Tx1/Tx2 meters read -48.6 dBFS (ORx -28.7 minus 20 dB, as expected) |
| Loopback timeout (2 s) | PASS, EXPIRED set, ACTIVE clear |
| Loopback D (ORX.SRC = 2) | PASS, ORX_HOST reads the Tx tone, -20.0 dBFS |
| Loopback B, gain 0.1, TX.INTERP = ORX.DECIM = 0, one Tx channel | ACTIVE, no UNDERRUN, but TX1_JESD / TX2_JESD stay silent, also with ORX.CTRL.ENABLE set: unresolved, needs the RTL owner |

Findings:
* The Tx meters (TX_JESD, TX_HOST) sit after TX.INTERP, before the TPL. The TPL's own DDS (Tx Injection "FPGA DDS") is not seen by them and loopback D does not carry it. They show the DMA / burst path. The GUI tooltips say so.
* ORx idle level is -28.7 dBFS with the Tx tone at -20 dBFS and 20 dB of attenuation: the tone is below that level, so the ORx meter does not move.
* The tool restores ORX.SRC, TX.CHAN_MASK, TX_SRC, DDS, LB_CTRL, CAP_CTRL and stops the burst; the meters were silent again at the end.
* Not done on the board: GUI buttons for loopback (the dialog needs a person), the Tx2 channel of loopback B.

## Loopback C (asked by the author 15:22Z; written before compile)
`tcfg-dbg-check` gets a step for C: Tx1 burst tone at -20 dBFS, ORX.CHAN_MASK = TX.CHAN_MASK, ORX.DECIM = TX.INTERP, ORX.SRC = 4, then the ORX_HOST meter. Expected -20 dBFS (the tone, via the Tx host words). Everything is restored at the end (ORX.SRC, ORX.CHAN_MASK, ORX.DECIM). No DSA change.
Result (board, 2026-12-15): PASS. With ORX.SRC = 4 the ORX_HOST meter reads -20.0 dBFS (peak -20.0), the Tx tone. All registers restored; meters silent again at the end. Limit: this reads the meter at the ORx host point; the packets themselves (C2H data with ORX.SRC = 4) were not captured and compared.
