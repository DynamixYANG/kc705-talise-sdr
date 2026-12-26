#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate the KC705 FMC HPC pin constraints for the ADRV9008-2 FMC card.

The FMC contact of every card signal is listed in CARD below. The pin assignment follows the ADI HDL adrv9009 reference constraints
(projects/adrv9009/zc706/system_constr.xdc, hdl_2023_r2); check it against the schematic of the card in use. The KC705 package pin of each FMC HPC contact comes from
ADI projects/common/kc705/kc705_fmc_hpc.txt (fetched into fpga/ext by fetch_fpga_deps.sh).

Six signals (TEST and GPIO_13/14/16/17/18) take their FMC contact from a local, untracked file
fpga/local/card_pins.cfg, one "<port> <FMC contact>" per line, e.g. "adrv9008_test <contact>". Fill them in from the
schematic of the card in use. The generator stops with an error if the file or an entry is missing.

  python3 fpga/scripts/gen_fmc_xdc.py            # rewrite fpga/projects/kc705_adrv9008/fmc_constr.xdc
  python3 fpga/scripts/gen_fmc_xdc.py --check    # fail if the committed file is stale
  python3 fpga/scripts/gen_fmc_xdc.py --map F    # use another kc705_fmc_hpc.txt
"""
import pathlib
import re
import sys

FPGA = pathlib.Path(__file__).resolve().parents[1]
MAP = FPGA / "ext" / "adi-hdl" / "projects" / "common" / "kc705" / "kc705_fmc_hpc.txt"
LOCAL = FPGA / "local" / "card_pins.cfg"
OUT = FPGA / "projects" / "kc705_adrv9008" / "fmc_constr.xdc"

LVDS = "IOSTANDARD LVDS_25"
LVDS_IN = "IOSTANDARD LVDS_25 DIFF_TERM TRUE"
CMOS = "IOSTANDARD LVCMOS25"

# (port, FMC contact, attributes, card net). Ports are those of projects/kc705_adrv9008/system_top.v.
CARD = [
    # AD9528 OUT1 FPGA_REF_CLK -> GBTCLK1
    ("ref_clk1_p", "B20", "", "FPGA_REF_CLK+ (AD9528 OUT1)"),
    ("ref_clk1_n", "B21", "", "FPGA_REF_CLK-"),
    # ORx link L=2: SERDOUT0/1
    ("rx_data_p[0]", "A2", "", "SERDOUT0+"),
    ("rx_data_n[0]", "A3", "", "SERDOUT0-"),
    ("rx_data_p[1]", "A6", "", "SERDOUT1+"),
    ("rx_data_n[1]", "A7", "", "SERDOUT1-"),
    # Tx link L=4: tx_data[n] -> SERDIN0, SERDIN3, SERDIN2, SERDIN1 (FPGA lane map {0 3 2 1})
    ("tx_data_p[0]", "A22", "", "SERDIN0+"),
    ("tx_data_n[0]", "A23", "", "SERDIN0-"),
    ("tx_data_p[1]", "A26", "", "SERDIN3+"),
    ("tx_data_n[1]", "A27", "", "SERDIN3-"),
    ("tx_data_p[2]", "C2", "", "SERDIN2+"),
    ("tx_data_n[2]", "C3", "", "SERDIN2-"),
    ("tx_data_p[3]", "A30", "", "SERDIN1+"),
    ("tx_data_n[3]", "A31", "", "SERDIN1-"),
    # JESD SYNC / SYSREF
    ("rx_os_sync_p", "G27", LVDS, "SYNCINB1+ (ORx framer B)"),
    ("rx_os_sync_n", "G28", LVDS, "SYNCINB1-"),
    ("tx_sync_p", "H7", LVDS_IN, "SYNCOUTB0+ (deframer A)"),
    ("tx_sync_n", "H8", LVDS_IN, "SYNCOUTB0-"),
    ("sysref_p", "G6", LVDS_IN, "FPGA_SYSREF+ (AD9528 OUT3)"),
    ("sysref_n", "G7", LVDS_IN, "FPGA_SYSREF-"),
    ("sysref_out_p", "D8", LVDS, "FPGA_SYSREF_OUT+"),
    ("sysref_out_n", "D9", LVDS, "FPGA_SYSREF_OUT-"),
    # SPI, 4-wire
    ("spi_csn_adrv9008", "D14", CMOS, "SPI_CS0"),
    ("spi_csn_ad9528", "D15", CMOS, "SPI_CS1"),
    ("spi_clk", "H13", CMOS, "SPI_CLK"),
    ("spi_mosi", "H14", CMOS, "SPI_DIN"),
    ("spi_miso", "G12", CMOS, "SPI_DOUT"),
    # AD9528 control
    ("ad9528_reset_b", "D26", CMOS, "FMC_CLK_RESETB"),
    ("ad9528_sysref_req", "D27", CMOS, "FMC_SYSREF_REQUEST"),
    # ADRV9008-2 control
    ("adrv9008_tx1_enable", "D17", CMOS, "TX1_ENABLE"),
    ("adrv9008_tx2_enable", "C18", CMOS, "TX2_ENABLE"),
    ("adrv9008_rx1_enable", "D18", CMOS, "RX1_ENABLE = ORX1_ENABLE"),
    ("adrv9008_rx2_enable", "C19", CMOS, "RX2_ENABLE = ORX2_ENABLE"),
    ("adrv9008_test", None, CMOS, "TEST (keep low)"),
    ("adrv9008_reset_b", "H10", CMOS, "RESETB"),
    ("adrv9008_gpint", "H11", CMOS, "GP_INTERRUPT"),
    ("adrv9008_gpio_00", "H19", CMOS, "GPIO_0"),
    ("adrv9008_gpio_01", "H20", CMOS, "GPIO_1"),
    ("adrv9008_gpio_02", "G18", CMOS, "GPIO_2"),
    ("adrv9008_gpio_03", "G19", CMOS, "GPIO_3"),
    ("adrv9008_gpio_04", "H25", CMOS, "GPIO_4"),
    ("adrv9008_gpio_05", "H26", CMOS, "GPIO_5"),
    ("adrv9008_gpio_06", "C22", CMOS, "GPIO_6"),
    ("adrv9008_gpio_07", "C23", CMOS, "GPIO_7"),
    ("adrv9008_gpio_08", "G25", CMOS, "GPIO_8"),
    ("adrv9008_gpio_09", "H22", CMOS, "GPIO_9"),
    ("adrv9008_gpio_10", "H23", CMOS, "GPIO_10"),
    ("adrv9008_gpio_11", "G21", CMOS, "GPIO_11"),
    ("adrv9008_gpio_12", "G22", CMOS, "GPIO_12"),
    ("adrv9008_gpio_13", None, CMOS, "GPIO_13"),
    ("adrv9008_gpio_14", None, CMOS, "GPIO_14"),
    ("adrv9008_gpio_15", "G24", CMOS, "GPIO_15"),
    ("adrv9008_gpio_16", None, CMOS, "GPIO_16"),
    ("adrv9008_gpio_17", None, CMOS, "GPIO_17"),
    ("adrv9008_gpio_18", None, CMOS, "GPIO_18"),
]


def norm(pin):
    """'G09' -> 'G9'"""
    m = re.match(r"([A-K])0*(\d+)$", pin)
    return f"{m.group(1)}{m.group(2)}" if m else pin


def load_map(path):
    fmc = {}
    for line in pathlib.Path(path).read_text().splitlines()[1:]:
        f = line.split()
        if len(f) >= 3 and f[2] != "#N/A":
            fmc[norm(f[0])] = (f[2], f[1], f[3] if len(f) > 3 else "")
    return fmc


def load_local():
    pins = {}
    if LOCAL.exists():
        for line in LOCAL.read_text().splitlines():
            f = line.split("#")[0].split()
            if len(f) == 2:
                pins[f[0]] = f[1]
    missing = [p for p, c, *_ in CARD if c is None and p not in pins]
    if missing:
        sys.exit(f"missing FMC contacts for {', '.join(missing)}: create {LOCAL} with one "
                 f"'<port> <FMC contact>' line per signal (see the docstring of {sys.argv[0]})")
    return pins


def render(fmc):
    local = load_local()
    out = ["# Generated by fpga/scripts/gen_fmc_xdc.py: ADRV9008-2 FMC card on the KC705 FMC HPC",
           "# (ADI projects/common/kc705/kc705_fmc_hpc.txt).",
           "# KC705 VADJ and the card interface supply must both be 2.5 V. Do not edit; change the generator.", ""]
    for port, contact, attrs, net in CARD:
        contact = contact or local[port]
        key = norm(contact)
        if key not in fmc:
            sys.exit(f"no KC705 pin for FMC contact {contact} ({port})")
        pin, name, bank = fmc[key]
        port_s = "{" + port + "}" if "[" in port else port
        out.append(f"set_property -dict {{PACKAGE_PIN {pin}{' ' + attrs if attrs else ''}}} [get_ports {port_s}]"
                   f"  ;## {contact} {name} {bank} {net}".rstrip())
    return "\n".join(out) + "\n"


def main():
    args = sys.argv[1:]
    path = MAP
    if "--map" in args:
        path = pathlib.Path(args[args.index("--map") + 1])
    text = render(load_map(path))
    if "--check" in args:
        if not OUT.exists() or OUT.read_text() != text:
            sys.exit(f"{OUT} is stale; run {sys.argv[0]}")
        return
    OUT.write_text(text)
    print(f"{OUT}: {len(CARD)} ports")


if __name__ == "__main__":
    main()
