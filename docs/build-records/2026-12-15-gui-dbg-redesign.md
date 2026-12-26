# GUI: DBG power meters, loopbacks A/B/C, tap capture, label reasons, UI redesign (record before compile)

Asked by the author on 2026-12-15 11:54Z: do everything that is not truly missing in FW/RTL, including the ORx power meter and a Tx digital-domain power meter, and apply the planned UI changes. Branch (development branch, not published here), based on (development branch, not published here) 87d062f. Bitstream 66c99bc, FW v1.6: `FEATURES = 0x6FF`, `CAPS = 0x112DF` (DBG present). No RTL or firmware change. Nothing here is tested on the board; the board is not touched. Tested on `transport=mock` (DeviceModel models DBG).

## Change
1. DBG access in `core/Dbg.*` (new): meters 0 ORX_JESD, 1 ORX_HOST, 2 TX1_JESD, 3 TX2_JESD, 4 TX_HOST (0x100 + 0x20 m; reading PWR_LO latches the set), dBFS conversion (mean I^2+Q^2 over 2^30 = 0 dBFS sine; peak against 32768), clips, DC, window counter. Loopback control `LB_CTRL / LB_GAIN / LB_DELAY / LB_TIMEOUT / LB_STATUS / LB_LAT`. Tap capture `CAP_CTRL / CAP_STATUS`.
2. Snapshot polls the five meters once a second when `CAPS.DBG`.
3. ORx page: ORx Level shows ORX_JESD (and ORX_HOST) average / peak dBFS, clips, window counter.
4. Tx page and Tx Injection: Tx digital level for Tx1 / Tx2 (TX_JESD) and the host stream (TX_HOST).
5. BIST page: loopback A / B (DBG.LB_CTRL, gain, timeout, LB_STATUS and LB_LAT), C (ORX.SRC = 4), D (ORX.SRC = 2). A and B drive the Tx DAC: the GUI asks for confirmation and checks the Tx attenuation first. Taps 0 to 6 and dual capture (Tap B) through CAP_CTRL, B/A gain, phase and delay from the two slots, then CAP_CTRL.EN is cleared again. L7a (taps, ramp) and the non-radiating part of L7b (meter against capture power).
6. Labels by reason: "Not on this board" (Rx page), "Needs firmware", "Needs FPGA update". The mock FW mask is NOT changed: the simulated radio would then have to answer all those RPCs; the mock still shows many "Needs firmware" badges.
7. UI redesign as in `docs/ui-redesign/PROPOSAL.md` (fonts, controls, grouped navigation, status bar, wording).

## Not done (really missing)
PMBus rails (firmware polling off), FPGA XADC values (XADC does not convert), 1GbE DHCP (`ETH1G_DHCP` not set), Rx pages (no Rx hardware), Tx attenuation table (no Talise API).

## Expected
Host build and ctest pass. On the board, once the author approves a test: meters read about the same as the ORx Capture FFT power; loopback A/B only with the Tx attenuation at 20 dB or more.

## Result (host only, mock backend)
Built with Ninja. ctest 81/81 passed (incl. 2 new Dbg tests and the GUI self-test with the overflow audit). Nothing was run against the board.
