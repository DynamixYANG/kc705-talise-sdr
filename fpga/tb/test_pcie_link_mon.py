# SPDX-License-Identifier: MIT
"""pcie_link_mon against a model of the XDMA cfg_mgmt port: finds the PCI Express capability by walking the
list, follows speed / width changes and link drops, and never hangs on a port that does not answer."""
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, ClockCycles

import tbutil


class CfgSpace:
    def __init__(self, dut, seed=1):
        self.dut = dut
        self.rng = random.Random(seed)
        self.speed, self.width = 2, 8
        self.mute = False
        self.reads = []
        # capability list: 0x40 (power management) -> 0x48 (MSI) -> 0x70 (PCI Express)
        self.mem = {0x0D: 0x40, 0x10: 0x4801, 0x12: 0x7005, 0x1C: 0x0002_0010}

    def word(self, a):
        if a == 0x1C + 4:                                     # Link Control / Status
            return (self.speed << 16) | (self.width << 20) | 0x0040 | (1 << 28)
        return self.mem.get(a, 0)

    async def run(self):
        d = self.dut
        d.cfg_done.value = 0
        while True:
            await RisingEdge(d.pcie_clk)
            if not d.cfg_read.value.is_resolvable or not int(d.cfg_read.value) or self.mute:
                continue
            a = int(d.cfg_addr.value)
            await ClockCycles(d.pcie_clk, self.rng.randint(1, 8))
            self.reads.append(a)
            d.cfg_read_data.value = self.word(a)
            d.cfg_done.value = 1
            await RisingEdge(d.pcie_clk)
            d.cfg_done.value = 0
            await RisingEdge(d.pcie_clk)


def link(dut):
    v = int(dut.pcie_link.value)
    return {"speed": v & 0xF, "width": (v >> 4) & 0x3F, "up": (v >> 16) & 1, "valid": (v >> 17) & 1}


@cocotb.test()
async def walk_change_drop_timeout(dut):
    cocotb.start_soon(Clock(dut.pcie_clk, 4, unit="ns").start())
    cocotb.start_soon(Clock(dut.pkt_clk, 4.1, unit="ns").start())
    cfg = CfgSpace(dut)
    dut.link_up.value = 0
    dut.cfg_done.value = 0
    dut.cfg_read_data.value = 0
    dut.pcie_rstn.value = 0
    dut.pkt_rst.value = 1
    await ClockCycles(dut.pkt_clk, 8)
    dut.pcie_rstn.value = 1
    dut.pkt_rst.value = 0
    cocotb.start_soon(cfg.run())
    await ClockCycles(dut.pkt_clk, 4)
    dut.link_up.value = 1
    await ClockCycles(dut.pkt_clk, 400)
    assert link(dut) == {"speed": 2, "width": 8, "up": 1, "valid": 1}, link(dut)
    assert cfg.reads[:5] == [0x0D, 0x10, 0x12, 0x1C, 0x20], cfg.reads[:6]
    assert int(dut.pcie_events.value) == 0
    cfg.speed, cfg.width = 1, 4                               # retrained to Gen1 x4
    await ClockCycles(dut.pkt_clk, 400)
    assert (link(dut)["speed"], link(dut)["width"]) == (1, 4)
    assert int(dut.pcie_events.value) == 1 << 16
    dut.link_up.value = 0
    await ClockCycles(dut.pkt_clk, 20)
    assert (link(dut)["up"], link(dut)["valid"]) == (0, 0)
    assert int(dut.pcie_events.value) == (1 << 16) | 1
    dut.link_up.value = 1
    cfg.mute = True                                           # no answer: give up and poll again
    await ClockCycles(dut.pkt_clk, 600)
    assert link(dut)["valid"] == 0
    cfg.mute = False
    await ClockCycles(dut.pkt_clk, 600)
    assert link(dut) == {"speed": 1, "width": 4, "up": 1, "valid": 1}, link(dut)
    assert int(dut.pcie_events.value) == (1 << 16) | 1, "unchanged link must not count"


def test_pcie_link_mon():
    tbutil.run("pcie_link_mon", [tbutil.RTL / "xport/pcie_link_mon.v", tbutil.RTL / "common/cdc.v"],
               "test_pcie_link_mon", parameters={"POLL_CLKS": 50, "TIMEOUT_CLKS": 100})
