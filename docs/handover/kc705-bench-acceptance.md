# KC705 bench acceptance

Host `Ubuntu 22.04 host PC` · FPGA `334430c7` · PCIe `/dev/xdma0`

The MicroBlaze ELF was built locally from the M1 source and the changes in
the companion firmware checkout. It is loaded into volatile RAM over JTAG.

## Hardware checks

| Function | Bench verification |
| --- | --- |
| Fractional LO | Requested 2400.123456 MHz and read back 2400123456 Hz. Restored 2400 MHz. |
| LO recalibration | Exercised auto mode below and above its 100 MHz threshold, plus explicit recalibration. Read back the target frequencies and zero calibration error masks. |
| ORx RF/AUX source | Switched to the alternate source and back. Read back the active source from the Talise mux and verified that both JESD links remained in DATA. |
| JESD PHY PRBS | PRBS7, PRBS15 and PRBS31 passed in both directions. All 18 one-second windows returned zero active-lane errors. The earlier bring-up iteration showed one saturated Tx lane counter. The final firmware allows the checker to settle before clearing the counters. Deliberate Tx error injection and ORx polynomial mismatch both gave nonzero counts. |
| GTX Tx drive | Read the defaults, changed TXDIFFCTRL from 8 to 9, read it back, and restored 8. The ADXCVR settings are shared by all four Tx lanes. |
| ORx eye scan | Sampled a 9 × 9 grid on each ORx GTX receiver using channel DRP. The center had a nonzero sample count and zero errors, and outer points registered errors. Axes and counters are in GTX units. |
| Advanced Tx and calibration | Checked GPIO attenuation stepping from 30.000 to 30.050 dB and restored the original mode and attenuation. Exercised tracking-batch read/write, ORx DC M-shift read/write, the external LOL reset command for both Tx channels, and PA threshold and flag readback. Checked NCO enable register values with the radio off. |
| DAC full scale | Staged +3 dB, reinitialized, and verified the applied setting. Staged and restored 0 dB. |
| Framer and ADC | PRBS7/15/31 and ramp generator selection were verified by Talise register readback. Baseband mode was restored. Four AuxADC channels returned conversions. ADC millivolt values use the nominal transfer function. |

The NCO test checks programming with RF disabled. It does not measure an
emitted tone. PA alarm readback was exercised without driving the output to
an alarm condition. Autonomous PA attenuation is disabled in this Talise
API because of a silicon issue, and the GUI identifies the supported
operation as alarm measurement. External LOL reset was verified at the
command level without quantifying RF leakage.

## RTL dependency

The KC705 UCD9248 PMBus signals are on FPGA bank 32, as documented in AMD
UG810. The deployed project has no PMBus pins or controller in its board
design and no PMBus telemetry block in the register window. The existing
AXI IIC path serves the PCA9548 board-management mux. Exposing PMBus
through the MicroBlaze requires a bitstream change. The external J39
adapter is a separate access path and was not present on this bench.

## Software regression

The M1 host suite passed 60/60 tests. The GUI backend passed 17/17 tests,
and the Qt GUI self-test passed. The deployed ELF SHA-256 is
`33328c9722b90cf9848d6a005c99c87d1717c75e495d674f26565223ff503394`.
