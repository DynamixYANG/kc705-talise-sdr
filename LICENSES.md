# Licensing notes

This repository's own code is MIT (`LICENSE`, copyright DynamixYANG); `gnuradio/examples/ofdm` is GPL-3.0-or-later. Five files in `fpga/projects/kc705_adrv9008` derive from ADI HDL and keep ADI's BSD notice. The points below matter when distributing builds.

## Third-party components (fetched by `scripts/fetch_deps.sh`, not committed)

| Component | Used by | License | Notes |
|---|---|---|---|
| SoapySDR 0.8.1 | host/soapy | Boost Software License 1.0 | Permissive; our module links it dynamically. |
| ADI no-OS (2023_R2), platform + drivers | firmware/kc705-cfgd | ADI BSD (`LICENSE_ADI_BSD`), some files GPL/other per header | Check each file's header before copying. |
| **Talise API** (`no-OS/drivers/rf-transceiver/talise/api`, fetched by `scripts/fetch_deps.sh`) | firmware/kc705-cfgd only | ADI Source Code Software License Agreement 20130524-CISC-CTSLA (`api/LICENSE.txt`). Object code and source may be distributed if (1) a complete copy of the license and all notices travel with it, (2) the API is not combined with software that would put it under different terms, (3) modified files are marked, (4) ADI's name is not used for endorsement. Many files also carry an `SPDX: GPL-2.0` line; the license text above is the binding one. | Keep it out of GPL code and out of this repository (script-fetched only). A firmware binary that contains it must ship with `LICENSE.txt`. |
| **Talise ARM and stream images** (`TaliseTxArmFirmware.bin`, `TaliseStream.bin`, fetched by `firmware/jesd-bringup/scripts/fetch_talise.sh`; they are linked into the firmware) | firmware | ADI Software License Agreement the ADI Talise firmware software license agreement (fetched as `TALISE_FIRMWARE_SOFTWARE_LICENSE_AGREEMENT.txt`) | Object-code distribution is licensed only as part of the licensee's own product ("Distribution is limited to Licensed Software in object code form that is incorporated into Licensee products", section 2), and section 4 forbids delivering it apart from such products to third parties without a written agreement with ADI. **A prebuilt firmware image that embeds these files is therefore not published here.** Build the firmware yourself from the fetched files. Section 5 also asks for ADI's consent before publishing benchmark results of the licensed software. |
| AMD dma_ip_drivers (XDMA) | host kernel driver | Dual BSD/GPL (kernel module) | Built and loaded separately; user space talks to it through `/dev/xdma*`, no linking. |
| GoogleTest | host tests | BSD-3-Clause | Test-only. |
| ADI HDL (hdl_2023_r2), fetched by `fpga/scripts/fetch_fpga_deps.sh` | fpga/ | Most cores used here (axi_clkgen, axi_sysid, sysid_rom, TPL ADC/DAC, axi_adxcvr, util_adxcvr) are dual ADI BSD / GPL-2; the **JESD204 link layer cores (jesd204_rx/tx, axi_jesd204_rx/tx) are ADIJESD204: GPL-2.0 only, with a separate commercial license** (`LICENSE_ADIJESD204`) | Distributing a bitstream that contains the JESD204 cores requires releasing the source of the entire project (excluding the tool/FPGA vendor's own libraries) under GPL-2 terms and shipping the `LICENSE_ADIJESD204` text with it. ADI asks, without requiring it, for the acknowledgement "The design and implementation of the JESD204 HDL Core used in this project is copyright (c) 2016-2023, Analog Devices, Inc." The BSD-licensed cores need their copyright notice and license text in the distribution. AMD IP (XDMA/PCIe, MIG, transceivers) comes from the AMD tools and is not covered by this source release. |
| verilog-ethernet (if chosen for 10GbE) | fpga/ | MIT | AMD 10G Ethernet Subsystem alternative needs a paid license. |
| GNU Radio / gr-soapy / Gqrx | users of the driver | GPL-3.0 | Loading our SoapySDR module from a GPL app is normal use; if a combined binary is distributed, our module must be GPL-compatible. A permissive license (MIT/BSD/BSL) for host/ keeps this simple. |

## Recommendation

* host/, tools/, common/: MIT.
* firmware/kc705-cfgd: ADI BSD-compatible terms, because it is combined with the Talise API.
* fpga/rtl: MIT source files; a bitstream that includes the ADI JESD204 cores is distributed under GPL-2.0 terms together with this source (MIT is GPL-compatible). Third-party files under `fpga/rtl` keep their own notices (verilog-ethernet: MIT).
* gnuradio/examples/ofdm: GPL-3.0-or-later (per the file header); keep it in its own directory, nothing else links it.
* Repository-level LICENSE: MIT. Files carry SPDX identifiers.

Distribution rules for the binaries released with this repository:

* Bitstream: ship the JESD204 license text and ADI BSD notices; the matching source is this repository, but the released bitstream was built before the part-number rename, so source and bitstream do not correspond byte for byte.
* Firmware image: **not released** (see the Talise ARM/stream row); build it locally.
* GUI binary: contains no Talise code. It links Qt 6.2.4 dynamically (LGPL-3.0); ship it together with `LICENSE` and the `licenses/` folder (`QT-NOTICE.md`, `LGPL-3.0.txt`, `GPL-3.0.txt`). Qt source address and the right to replace the Qt libraries are stated in `licenses/QT-NOTICE.md`.
