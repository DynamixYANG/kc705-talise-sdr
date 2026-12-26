# Talise Config Tool support on KC705 and ADRV9008-2

Historical baseline: FPGA build `334430c7`, running M1 firmware built from `b12fdff`.
The board reports firmware contract 1.1 and feature mask `0x0008e347`
via `CAPS_GET`. The table describes this combination. See the [later hardware acceptance](kc705-bench-acceptance.md) and [current GUI guide](talise-config-gui.md) for subsequent updates.

| GUI area | Available | Missing or limited |
| --- | --- | --- |
| Init | Chip identity, init log, step timings, calibration abort during the safe init-cal window | One FPGA-compatible profile (`tx491_orx491`). The fixed FPGA lane rate precludes switching to the other profiles from this GUI. |
| Tx and ORx | Radio on/off, Tx and ORx channel enables, FPGA TPL DDS and DMA, basic LO and gain controls | Dedicated LO retune with auto re-calibration, runtime ORx LO source switch, advanced Talise Tx and calibration controls, and Talise framer test patterns. The use case chooses the ORx LO source. |
| JESD and clocks | JESD link status and configuration readback, AD9528 configuration and SYSREF | JESD PRBS, eye scan, and programmable GTX drive. The current clock wiring has no external 10 MHz reference input to the AD9528. MCS uses UART on the running image. |
| Monitor | ADRV9008 temperature and basic status | AuxADC and PMBus monitoring, plus FPGA XADC and the telemetry register block. FPGA telemetry depends on the bitstream as well. |
| EEPROM and board I/O | Raw SPI, I²C read/scan, read-only EEPROM | FMC LPC EEPROM returned hardware error 4097 on this bench. This is separate from support for the EEPROM RPC. |
| Main Rx | ORx capture is available on the ORx path | Main Rx controls and framer A are unavailable on the ADRV9008-2 board. |
| Transport | PCIe and the existing SFP+ path | RJ45 1GbE GUI controls and DHCP require the corresponding FPGA features. |

## MCS status update

The updated firmware adds read-only `MCS_STATUS` (`0x0016`). The reply
contains the Talise status byte saved after the most recent synchronization
sequence. The RPC returns `NOT_READY` until a status is available. The GUI
enables **Read MCS** only when firmware advertises `FW_MCS_STATUS` (bit 21).

The GUI requires an explicit `FW_GTX_DRIVE` capability (bit 22) for GTX
drive edits. The existing `FW_JESD_CFG` capability describes JESD
configuration readback. The initial M1 and MCS-only builds do not advertise GTX drive writes. The later acceptance build advertises and tests the dedicated capability.

## Framer B and AuxADC update

The diagnostics image adds Framer B ADC data, PRBS7, PRBS15, PRBS31 and
ramp selection through `FRAMER_TEST` (feature bit 11). PRBS uses
serializer injection. Ramp uses framer input injection. On the bench,
SPI readback matched all five settings, invalid input was rejected,
and normal sampling mode was restored with both JESD links up. This
test did not measure a PRBS bit-error rate.

`AUXADC_READ` (feature bit 12) makes the four channels available in
Monitor. A 16-sample conversion on each channel returned 12-bit codes
33, 2108, 2250 and 2166. Millivolts are nominal estimates from the
ADI UG-1295 transfer function and were not checked against a calibrated
voltage source. Invalid channel and sample counts were rejected.
