# kc705-cfgd (MicroBlaze configuration firmware)

`src/rpc_server.c` is the whole RPC protocol and bring-up state machine, in portable C99. It talks to
the radio through `src/radio.h` (`kc705_radio_ops_t`). Two backends:

* `radio_sim.c` (done): software model, compiled into the host simulator and tests.
* `radio_talise.c` (done, runs on the board, current firmware v1.7): ADRV9008-2 through the ADI Talise API, reusing the
  verified jesd-bringup platform layer and sequence. `main.c` serves the mailbox, starts INIT at
  power-up, publishes FW_HEARTBEAT and has a UART console (`help`).

Build and load:

```
cd firmware/jesd-bringup && scripts/fetch_talise.sh && python3 scripts/gen_sources.py
cd ../kc705-cfgd && scripts/check_host.sh        # host gcc compile + link against the Talise API
xsct scripts/build_fw.tcl [system_top.xsa]       # -> build/kc705_cfgd.elf
xsct: connect; targets -set -filter {name =~ "MicroBlaze*"}; stop; dow build/kc705_cfgd.elf; con
```

Boot from flash (no JTAG): `boot/bootloader.c` sits in the MicroBlaze LMB BRAM of the bitstream and copies
the firmware image from BPI flash offset 0x01000000 into DDR3 at power-up.

```
xsct scripts/build_boot.tcl <system_top.xsa>     # bootloader, updatemem -> build/boot/system_top_boot.bit,
                                                 # mkimage -> build/boot/kc705_cfgd_flash.bin
vivado -mode batch -source scripts/program_flash.tcl -tclargs build/boot   # bit at 0x0, image at 0x01000000
```

Keep SW13 A25/A24 = 00. A blank or corrupt image makes the bootloader print why on the UART and wait, so
JTAG loading (`dow`) still works. To update only the firmware, rerun build_fw.tcl + build_boot.tcl and
program again.

On the board only `tx491_orx491` exists (the FPGA links are fixed at 9.8304 Gb/s); use cases that
recommend `tx245_orx245` keep the current profile. JESD PRBS, eye scan, custom gain tables and an
external 10 MHz reference answer NOT_SUPPORTED. The backend answers JOB_STATUS / STATUS from inside
long steps (init cals, ARM load) through `kc705_rpc_service()`.

## Config Tool firmware contract v1.1

The M1 RPCs add capability detection, chip identity, initialization logs/timings, radio on/off, Tx and
ORx enables, JESD/profile diagnostics, calibration abort, Tx TPL DDS/source selection, raw SPI, and
AD9528 status/read/stage/apply/SYSREF. Runtime channel selection applies to two initialized Tx paths and
one initialized ORx input. The use case still supplies the operating mask and calibration masks at init.
The ADRV9008-2 image exposes a single ORx and returns NOT_SUPPORTED for the main-Rx RPC slots.

On the December 13 handoff bitstream (334430c), discover firmware features via CAPS_GET. New RTL
registers including SYS.FW_FEATURES require the corresponding FPGA revision. I2C bus 0 is the board's
AXI IIC through the PCA9548. The firmware programs Si5324 once at boot and reads FMC/KC705 EEPROM
through read-only RPCs. AD9528 staging is in RAM. APPLY performs a full bring-up job, and its keep
flag applies for the life of the firmware instance. `TX_SRC` uses 0 for DDS and 2 for the dp_core path
(stream or DDR3 playback).

### Cloud-built JTAG ELF

With a MicroBlaze GCC/Newlib toolchain, `scripts/build_jtag.sh` builds an ELF without an XSA.
It starts at 0x81000000 within the documented DDR region reserved for firmware. The loader assumes
that the compatible KC705 bitstream is already configured and DDR calibrated.

```bash
# From firmware/kc705-cfgd after fetching and generating Talise dependencies.
scripts/build_jtag.sh
readelf -h -l build/jtag/kc705_cfgd.elf
sha256sum build/jtag/kc705_cfgd.elf
# On the machine attached to KC705, with Vitis/XSCT set up and the ELF copied there.
xsct scripts/load_fw.tcl /path/to/kc705_cfgd.elf
```

Set `MB_CC`, `MB_NEWLIB_INCLUDE` and `MB_NEWLIB_LIB` if GCC and the little-endian Newlib
headers/library are packaged in different paths. The Tcl loader downloads volatile firmware. The
original Vitis/XSA build above remains available. Check UART for the firmware banner and INIT result,
then read CAPS_GET, CHIP_INFO, AD9528_STATUS and the EEPROM over the existing PCIe mailbox.

Licensing: the Talise API is under ADI's ADI Talise API license; keep it in this firmware only
(see `LICENSES.md`).

## Board facts from the FPGA design (fpga/README.md section 4, cc535f2)

| Item | Value |
|---|---|
| Register window (MicroBlaze) | 0x7C000000, 128 KB; same layout as PCIe BAR0 / UDP control |
| ADI cores | +0x10000 tx_xcvr, +0x11000 orx_xcvr, +0x12000 tx_tpl (8 KB), +0x14000 tx_jesd (16 KB), +0x18000 orx_jesd (16 KB), +0x1C000 orx_tpl (8 KB) |
| axi_clkgen (device clock) | 0x43C00000, MicroBlaze only |
| DDR3 | 0x80000000; firmware owns the first 64 MB; burst regions start at 0x84000000 (960 MB) |
| IRQs | 12 mailbox, 13 Tx JESD, 14 ORx JESD |
| SPI | cs0 ADRV9008, cs1 AD9528 |
| GPIO | 59 AD9528 reset, 58 sysref_req, 57/56 TX1/TX2 enable, 55/54 ORx1/ORx2 enable (ORed with TDD; GPIO 60 picks which one TDD drives), 53 test, 52 ADRV9008 reset_b, 51 gpint, 50..32 ADRV9008 GPIO |
| Si5324 | must be programmed to 156.25 MHz over I2C, otherwise the SFP link stays down |
| JESD | Tx deframer A L=4 M=4 F=2; ORx framer B L=2 M=2 F=2 on SERDOUT0/1 |
| Lane maps | ADRV9008 ORx crossbar: ORx lane n -> SERDOUTn; FPGA Tx lane map {0 3 2 1} |

The mailbox doorbell can use IRQ 12 instead of polling in `main.c`.
