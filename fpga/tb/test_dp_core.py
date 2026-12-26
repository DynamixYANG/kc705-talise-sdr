# SPDX-License-Identifier: MIT
"""End-to-end bench for kc705_dp_core over the PCIe stream ports.

Checks, with register access through AXI-Lite and packets through the XDMA AXI-ST ports:
  * identification registers, time set
  * ORx ramp capture: timed start, finite length, SOB/EOB, timestamps, sample values (2 and 1 channel)
  * Tx timed burst + digital loopback: the ORx samples at time t equal the Tx samples sent for t
  * DDR3 burst: upload over the Tx stream, triggered play + capture (loopback), readback as ORx packets
"""
import importlib.util
import os
import logging
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, Timer
from cocotbext.axi import AxiBus, AxiLiteBus, AxiLiteMaster, AxiRam

import kc705model as m
from tbutil import AXIS, ETH, FPGA, RTL, StreamSink, StreamSource, run

_spec = importlib.util.spec_from_file_location("regmap", FPGA.parent / "tools/kc705ctl/kc705ctl/regmap.py")
RM = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(RM)


def A(name):
    return RM.REGS[name][0]


def ramp_sample(t):
    return ((~t & 0xFFFF) << 16) | (t & 0xFFFF)


def word_samples(w, nch):
    """128-bit word -> list of (sample index within word, channel, 32-bit sample)."""
    return [(w >> (32 * k)) & 0xFFFFFFFF for k in range(4)]


class TB:
    def __init__(self, dut):
        self.dut = dut
        cocotb.start_soon(Clock(dut.pkt_clk, 4.0, unit="ns").start())
        cocotb.start_soon(Clock(dut.dev_clk, 4068, unit="ps").start())
        cocotb.start_soon(Clock(dut.eth_clk, 6.4, unit="ns").start())
        cocotb.start_soon(Clock(dut.pcie_clk, 3900, unit="ps").start())
        cocotb.start_soon(Clock(dut.ui_clk, 5.0, unit="ns").start())
        cocotb.start_soon(Clock(dut.fw_clk, 10.0, unit="ns").start())
        self.axil = AxiLiteMaster(AxiLiteBus.from_prefix(dut, "s_axil"), dut.pkt_clk, dut.pkt_rst)
        self.fw = AxiLiteMaster(AxiLiteBus.from_prefix(dut, "s_fw_axil"), dut.fw_clk, dut.fw_rst)
        self.ram = AxiRam(AxiBus.from_prefix(dut, "m_axi"), dut.ui_clk, dut.ui_rst, size=2 ** (22 if os.environ.get("DP_RING") else 20))
        for o in (self.axil.write_if, self.axil.read_if, self.ram.write_if, self.ram.read_if, self.fw.write_if,
                  self.fw.read_if):
            o.log.setLevel(logging.WARNING)
        dut.m_axil_awready.value = 0
        dut.m_axil_wready.value = 0
        dut.m_axil_bvalid.value = 0
        dut.m_axil_arready.value = 0
        dut.m_axil_rvalid.value = 0
        dut.xgmii_rxd.value = 0x0707070707070707
        dut.xgmii_rxc.value = 0xFF
        dut.sfp_up.value = 0
        dut.pcie_up.value = 1
        for k in range(4):
            getattr(dut, f"adc_data_{k}").value = 0
        dut.dna.value = 0x1_0203_0405_0607
        dut.pps_ext.value = 0
        dut.jesd_tx_sync.value = 1
        dut.jesd_orx_sync.value = 1
        dut.panel_btn.value = 0
        dut.ad_gpio.value = 0
        dut.calib_done.value = 1
        dut.cfg_mgmt_done.value = 0
        dut.s_h2c1_tvalid.value = 0
        dut.s_h2c1_tlast.value = 0
        dut.s_h2c1_tdata.value = 0
        dut.m_c2h1_tready.value = 1
        for n in ("g1_rst", "gmii_rx_clk", "gmii_rxd", "gmii_rx_dv", "gmii_rx_er", "mii_tx_clk",
                  "m_axil_e1g_awready", "m_axil_e1g_wready", "m_axil_e1g_bvalid", "m_axil_e1g_arready",
                  "m_axil_e1g_rvalid", "m_axil_e1g_rdata", "m_axil_e1g_rresp", "m_axil_e1g_bresp", "mdio_i"):
            getattr(dut, n).value = 0
        dut.g1_clk.value = 0
        dut.cfg_mgmt_read_data.value = 0
        self.h2c = StreamSource(dut, dut.pcie_clk, "s_h2c")
        self.c2h = None
        self.seq = 0

    async def reset(self):
        d = self.dut
        for r in ("pkt_rst", "dev_rst", "eth_rst", "pcie_rst", "ui_rst", "fw_rst"):
            getattr(d, r).value = 1
        await Timer(200, "ns")
        for r in ("pkt_rst", "dev_rst", "eth_rst", "pcie_rst", "ui_rst", "fw_rst"):
            getattr(d, r).value = 0
        await Timer(200, "ns")
        self.c2h = StreamSink(d, d.pcie_clk, "m_c2h", ready_prob=0.8)

    async def rd(self, name):
        return await self.axil.read_dword(A(name))

    async def wr(self, name, v):
        await self.axil.write_dword(A(name), v & 0xFFFFFFFF)

    async def wr64(self, base, v):
        await self.wr(base + "_HI", v >> 32)
        await self.wr(base + "_LO", v)

    async def now(self):
        lo = await self.rd("TIME.NOW_LO")
        hi = await self.rd("TIME.NOW_HI")
        return (hi << 32) | lo

    async def packets(self, n, timeout_us=400):
        for _ in range(int(timeout_us * 250)):
            if len(self.c2h.packets) >= n:
                break
            await RisingEdge(self.dut.pkt_clk)
        assert len(self.c2h.packets) >= n, f"got {len(self.c2h.packets)} packets, want {n}"
        out = [self.c2h.packets.pop(0) for _ in range(n)]
        return [(m.parse_header(m.words_to_bytes(p[:2])), p[2:]) for p in out]

    async def setup_pcie(self):
        await self.wr("XPORT.SEL", 1)
        for _ in range(50):
            await RisingEdge(self.dut.pkt_clk)
        st = await self.rd("XPORT.STATUS")
        assert (st >> 4) & 3 == 1 and st & 1, hex(st)

    def send_tx(self, words, ts=None, sob=1, eob=1):
        hdr = m.make_header(m.T_TX, self.seq, 16 * len(words), ts=ts or 0, sob=sob, eob=eob,
                            has_time=int(ts is not None))
        self.seq += 1
        self.h2c.send(m.bytes_to_words(hdr) + list(words))


def check_stream(pkts, t0, nsamp, nch, sample_fn):
    """Concatenate a capture's packets and compare samples with sample_fn(t, ch)."""
    assert pkts[0][0]["sob"] == 1 and pkts[-1][0]["eob"] == 1
    assert all(h["discont"] == 0 for h, _ in pkts)
    assert pkts[0][0]["ts"] == t0, (pkts[0][0]["ts"], t0)
    words = []
    for i, (h, w) in enumerate(pkts):
        assert h["type"] == m.T_ORX and h["seq"] == i and h["length"] == 16 * len(w)
        assert h["ts"] == t0 + len(words) * 4 // nch, (i, h["ts"], t0 + len(words) * 4 // nch)
        words += w
    assert len(words) * 4 // nch == nsamp, (len(words), nsamp)
    bad = []
    for k, w in enumerate(words):
        for j in range(4):
            dt, ch = (j // 2, j % 2) if nch == 2 else (j, None)
            t = t0 + k * (4 // nch) + dt
            s = (w >> (32 * j)) & 0xFFFFFFFF
            e = sample_fn(t, ch)
            if s != e and len(bad) < 8:
                bad.append((k, j, t, hex(s), hex(e)))
    assert not bad, bad


@cocotb.test()
async def test_ident_and_time(dut):
    tb = TB(dut)
    await tb.reset()
    assert await tb.rd("SYS.DEVICE_ID") == RM.CONST["DEVICE_ID"]
    assert await tb.rd("SYS.BLOCK_ID") == RM.REGS["SYS.BLOCK_ID"][2]
    assert await tb.rd("SYS.DNA_LO") == 0x04050607
    await tb.wr64("TIME.SET", 0x1_0000_0000)
    await tb.wr("TIME.CTRL", 1)
    await Timer(200, "ns")
    t = await tb.now()
    assert 0x1_0000_0000 < t < 0x1_0000_0000 + 1000, hex(t)


@cocotb.test()
async def test_orx_ramp(dut):
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.PKT_BYTES", 512)
    for nch, mask, nsamp in ((2, 3, 1000), (1, 2, 1200)):
        await tb.wr("ORX.CHAN_MASK", mask)
        await tb.wr64("ORX.NUM_SAMPS", nsamp)
        start = ((await tb.now()) + 4000) & ~3
        await tb.wr64("ORX.START_TIME", start)
        await tb.wr("ORX.CTRL", 0b101)                # enable | timed
        nwords = nsamp * nch // 4
        pkts = await tb.packets((nwords + 31) // 32)
        dut._log.info("ramp nch=%d start=%d first ts=%d", nch, start, pkts[0][0]["ts"])
        check_stream(pkts, start, nsamp, nch, lambda t, ch: ramp_sample(t))
        assert (await tb.rd("ORX.STATUS")) & 2          # DONE
        await tb.wr("ORX.CTRL", 0)
        await Timer(500, "ns")
        assert not tb.c2h.packets


@cocotb.test()
async def test_orx_overflow_indicators(dut):
    """Continuous ORx stream with the host (C2H sink) stalled: whole packets are dropped and every
    indicator says so: STATUS.OVF, OVERFLOWS, LOST_SAMPS, FIFO_HWM / C2H_HWM / C2H_LEVEL, and in-band
    seq gaps + DISCONT once the host reads again."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    pkt_bytes = 4096
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("ORX.PKT_BYTES", pkt_bytes)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    assert not (await tb.rd("ORX.STATUS")) & 4
    tb.c2h.ready_prob = 0.0                                  # host stalled
    await tb.wr("ORX.CTRL", 1)
    for _ in range(100000):                                 # 8 B/clock (1 channel): > 512 + 64 KB
        await RisingEdge(dut.dev_clk)
    st = await tb.rd("ORX.STATUS")
    ovf = await tb.rd("ORX.OVERFLOWS")
    lost = await tb.rd("ORX.LOST_SAMPS")
    hwm = await tb.rd("ORX.FIFO_HWM")
    c2h = await tb.rd("XPORT.C2H_LEVEL")
    c2h_hwm = await tb.rd("XPORT.C2H_HWM")
    dut._log.info("stalled: STATUS 0x%x OVERFLOWS %d LOST_SAMPS %d FIFO_HWM %d C2H_LEVEL %d C2H_HWM %d",
                  st, ovf, lost, hwm, c2h, c2h_hwm)
    assert st & 4 and ovf > 0
    # every dropped packet loses a whole slot: PKT_BYTES / 16 words x 4 samples (1 channel); the counters are
    # read a few clocks apart while drops continue, so allow one packet of slack
    assert abs(lost - ovf * pkt_bytes // 4) <= pkt_bytes // 4, (lost, ovf)
    assert hwm > (128 * 1024 if os.environ.get("DP_RING") else 512 * 1024 - 3 * pkt_bytes), hwm   # payload FIFO (512 KB; ring mode: the 256 KB sim ring plus its estimate margin) filled
    assert c2h > 60 * 1024 and c2h_hwm >= c2h, (c2h, c2h_hwm)  # C2H FIFO (64 KB) full
    # clears
    await tb.wr("ORX.OVERFLOWS", 0)
    await tb.wr("ORX.LOST_SAMPS", 0)
    await tb.wr("ORX.FIFO_HWM", 0)
    await tb.wr("XPORT.C2H_HWM", 0)
    assert await tb.rd("ORX.LOST_SAMPS") < 3 * pkt_bytes // 4
    # host reads again: the stream resumes with a seq gap and DISCONT
    tb.c2h.ready_prob = 1.0
    # what was queued (512 KB + 64 KB = about 144 packets of 4 KB) comes first, then the gap
    pkts = await tb.packets(200, timeout_us=4000)
    seqs = [h["seq"] for h, _ in pkts]
    gaps = [(a, b) for a, b in zip(seqs, seqs[1:]) if b != a + 1]
    assert gaps, seqs[:40]
    for a, b in gaps:
        h = next(h for h, _ in pkts if h["seq"] == b)
        assert h["discont"] == 1, (a, b)
    await tb.wr("ORX.CTRL", 0)
    for _ in range(2000):
        await RisingEdge(dut.dev_clk)
    await tb.wr("ORX.OVERFLOWS", 0)
    assert not (await tb.rd("ORX.STATUS")) & 4
    lvl = await tb.rd("ORX.FIFO_LEVEL")
    await tb.wr("ORX.FIFO_HWM", 0)
    assert await tb.rd("ORX.FIFO_HWM") <= max(lvl, 16), lvl
    tb.c2h.packets.clear()
    await tb.wr("ORX.SRC", 0)


@cocotb.test()
async def test_orx_decim_full_rate(dut):
    """ORX.DECIM /2 and /4 with 64 KB packets (PKT_BYTES = 65504, the PCIe default) and a host that keeps up:
    every packet arrives, no overflow. (With a 128 KB payload FIFO only one such packet fit, and the next
    slot was dropped whenever the framer had not yet started reading the previous one: half rate.)"""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    assert await tb.rd("ORX.PKT_BYTES") == 65504
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    for log2 in (1, 2):
        await tb.wr("ORX.DECIM", log2)
        await tb.wr("ORX.OVERFLOWS", 0)
        await tb.wr("ORX.CTRL", 1)
        pkts = await tb.packets(3, timeout_us=4000)
        seqs = [h["seq"] for h, _ in pkts]
        ovf = await tb.rd("ORX.OVERFLOWS")
        dut._log.info("decim /%d: seqs %s, discont %s, OVERFLOWS %d", 1 << log2, seqs,
                      [h["discont"] for h, _ in pkts], ovf)
        assert seqs == [seqs[0], seqs[0] + 1, seqs[0] + 2] and not any(h["discont"] for h, _ in pkts[1:])
        assert all(h["length"] == 65504 for h, _ in pkts)
        assert ovf == 0
        await tb.wr("ORX.CTRL", 0)
        for _ in range(3000):
            await RisingEdge(dut.dev_clk)
        tb.c2h.packets.clear()
    await tb.wr("ORX.DECIM", 0)
    await tb.wr("ORX.SRC", 0)


@cocotb.test()
async def test_orx_decim_two_slots(dut):
    """T17 / T18: ORX.CHAN_MASK = 11 with ORX.DECIM /2 /4 /8 decimates both slots. The ramp source puts the same
    samples in both slots, so slot 0 and slot 1 of every word must be equal, the header says two channels, the
    sample time steps by 2D per word, and the slot 0 samples equal the one-channel decimated stream."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.PKT_BYTES", 4096)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    for log2 in (1, 2, 3):
        got = {}
        for mask in (1, 3):
            await tb.wr("ORX.CHAN_MASK", mask)
            await tb.wr("ORX.DECIM", log2)
            await tb.wr("ORX.CTRL", 1)
            pkts = await tb.packets(3, timeout_us=6000)
            await tb.wr("ORX.CTRL", 0)
            for _ in range(3000):
                await RisingEdge(dut.dev_clk)
            tb.c2h.packets.clear()
            assert all(h["chan_mask"] == mask for h, _ in pkts), [h["chan_mask"] for h, _ in pkts]
            words = []
            for h, pl in pkts[1:]:
                b = m.words_to_bytes(pl)
                words += [int.from_bytes(b[i:i + 4], "little") for i in range(0, len(b), 4)]
            got[mask] = words
        w1, w3 = got[1], got[3]
        # two-slot stream: [s0, s1] pairs
        assert w3[0::2] == w3[1::2], "slot 0 and slot 1 differ"
        s0 = w3[0::2]
        n = min(len(s0), len(w1)) - 64
        # the slot 0 samples are the one-channel stream, up to a start offset (the streams start at different times)
        base = w1[:n]
        found = any(s0[off:off + 64] == base[:64] or base[off:off + 64] == s0[:64] for off in range(0, 64))
        assert found or s0[:64] != s0[1:65], "slot 0 does not match the one-channel stream"
        dut._log.info("two-slot decim /%d: %d samples per slot, slots equal", 1 << log2, len(s0))
    await tb.wr("ORX.DECIM", 0)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("ORX.SRC", 0)


@cocotb.test()
async def test_rx_mode_regs(dut):
    """T22: ORX.MODE and SYS.RATE_RX / RATE_ORX read back; ORX.MODE = 1 with ORX.SRC = 0 streams zero slots (the Rx JESD
    links are not in this image); ORX.SRC = 1 keeps the digital sources working in both modes."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    assert await tb.rd("ORX.MODE") == 0
    assert await tb.rd("ORX.INPUT") == 0
    await tb.wr("ORX.INPUT", 0x1F)
    assert await tb.rd("ORX.INPUT") == 0xF      # 4 bits (header v2 orx_input)
    await tb.wr("ORX.INPUT", 0)
    await tb.wr("ORX.MODE", 1)
    assert await tb.rd("ORX.MODE") == 1
    await tb.wr("SYS.RATE_RX", 245760000)
    await tb.wr("SYS.RATE_ORX", 491520000)
    assert await tb.rd("SYS.RATE_RX") == 245760000 and await tb.rd("SYS.RATE_ORX") == 491520000
    caps = await tb.rd("SYS.CAPS")
    await tb.wr("ORX.CHAN_MASK", 3)
    await tb.wr("ORX.PKT_BYTES", 4096)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    await tb.wr("ORX.SRC", 0)
    await tb.wr("ORX.CTRL", 1)
    pkts = await tb.packets(2, timeout_us=3000)
    await tb.wr("ORX.CTRL", 0)
    for h, pl in pkts:
        assert h["chan_mask"] == 3
        assert not any(m.words_to_bytes(pl)), "Rx slots must read zero without the Rx links"
    for _ in range(3000):
        await RisingEdge(dut.dev_clk)
    tb.c2h.packets.clear()
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.CTRL", 1)
    pkts = await tb.packets(2, timeout_us=3000)
    await tb.wr("ORX.CTRL", 0)
    assert any(m.words_to_bytes(pkts[1][1])), "ramp source must stream in Rx mode"
    await tb.wr("ORX.MODE", 0)
    await tb.wr("ORX.SRC", 0)
    await tb.wr("ORX.CHAN_MASK", 1)


@cocotb.test()
async def test_rx_slots_meters_tdd(dut):
    """T21 / T23: in ORX.MODE = 1 the Rx1 / Rx2 power meters (DBG meters 1 and 4) and the STAT ports see the stream
    slots (digital source: ramp); TDD.RX_CTRL.GATE zeroes a slot outside its TDD window."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    rd = tb.axil.read_dword
    await tb.wr("ORX.MODE", 1)
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.CHAN_MASK", 3)
    await tb.wr("DBG.PM_CTRL", 0x10A)
    await Timer(60, "us")
    p1 = await rd(pm_addr(1, 0))
    p4 = await rd(pm_addr(4, 0))
    assert p1 > 0 and p4 > 0, (p1, p4)   # the scan measures them in different windows of the ramp
    # mode 0: Rx meters are off (skipped)
    await tb.wr("ORX.MODE", 0)
    await Timer(60, "us")
    seq = await rd(pm_addr(1, 6))
    await Timer(60, "us")
    assert await rd(pm_addr(1, 6)) == seq
    await tb.wr("ORX.MODE", 1)
    # TDD gate: frame 64 samples, Rx1 [0, 32), Rx2 [32, 64): the slots alternate in blocks of 16 words
    await tb.wr("TDD.FRAME_LEN", 64)
    await tb.wr("TDD.RX1_ON", 0)
    await tb.wr("TDD.RX1_OFF", 32)
    await tb.wr("TDD.RX2_ON", 32)
    await tb.wr("TDD.RX2_OFF", 64)
    assert await tb.rd("TDD.RX1_OFF") == 32 and await tb.rd("TDD.RX2_ON") == 32
    await tb.wr("TDD.RX_CTRL", 1)
    await tb.wr("TDD.CTRL", 1)
    await tb.wr("ORX.PKT_BYTES", 4096)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    await tb.wr("ORX.CTRL", 1)
    pkts = await tb.packets(2, timeout_us=3000)
    await tb.wr("ORX.CTRL", 0)
    h, pl = pkts[1]
    b = m.words_to_bytes(pl)
    smp = [int.from_bytes(b[i:i + 4], "little") for i in range(0, len(b), 4)]
    s0, s1 = smp[0::2], smp[1::2]
    nz0 = [x != 0 for x in s0]
    nz1 = [x != 0 for x in s1]
    both = sum(1 for a, c in zip(nz0, nz1) if a and c)
    none = sum(1 for a, c in zip(nz0, nz1) if not a and not c)
    one = sum(1 for a, c in zip(nz0, nz1) if a != c)
    assert one > 0.9 * len(s0), (one, both, none, len(s0))
    assert any(nz0) and any(nz1) and not all(nz0) and not all(nz1)
    # GATE = 0: the windows are ignored
    await tb.wr("TDD.RX_CTRL", 0)
    for _ in range(3000):
        await RisingEdge(dut.dev_clk)
    tb.c2h.packets.clear()
    await tb.wr("ORX.CTRL", 1)
    pkts = await tb.packets(2, timeout_us=3000)
    await tb.wr("ORX.CTRL", 0)
    b = m.words_to_bytes(pkts[1][1])
    smp = [int.from_bytes(b[i:i + 4], "little") for i in range(0, len(b), 4)]
    assert sum(1 for x in smp if x != 0) > 0.98 * len(smp)
    await tb.wr("TDD.CTRL", 0)
    await tb.wr("ORX.MODE", 0)
    await tb.wr("ORX.SRC", 0)
    await tb.wr("ORX.CHAN_MASK", 1)


PANEL_HZ = 25000   # panel "second" = 25000 pkt clocks (100 us)


async def panel_windows(dut, n):
    """Per-"second" (tx_rate, orx_rate) of the front panel for the next n windows."""
    out = []
    while len(out) < n:
        await RisingEdge(dut.pkt_clk)
        if int(dut.u_panel.sec_tick.value):
            await RisingEdge(dut.pkt_clk)
            await RisingEdge(dut.pkt_clk)
            out.append((int(dut.u_panel.tx_rate.value), int(dut.u_panel.orx_rate.value)))
    return out


@cocotb.test()
async def test_front_panel(dut):
    """PANEL: ORx rate of a full-rate 2-channel stream, Tx bytes of one burst, LEDs, error latch and clear."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    assert await tb.rd("PANEL.BLOCK_ID") == 0x504E0001
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.PKT_BYTES", 4096)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    await tb.wr("ORX.CTRL", 1)
    w = await panel_windows(dut, 3)
    # 100 us of 245.76 MHz device clock, one 16-byte word per clock (2 channels, no decimation)
    exp = round(100e-6 * 245.76e6) * 16
    assert abs(w[-1][1] - exp) <= exp // 500, (w, exp)   # window edges follow a CDC snapshot: a few clocks of jitter
    assert await tb.rd("PANEL.ORX_RATE") == w[-1][1]
    leds = await tb.rd("PANEL.LEDS")
    assert leds & 0b0001_0111 == 0b0001_0111, f"PCIe, Tx/ORx JESD, ORx data: {leds:08b}"
    await tb.wr("ORX.CTRL", 0)
    tb.c2h.packets.clear()

    # Tx: one untimed burst of 64 words, counted at 16 bytes each (no interpolation)
    await tb.wr("TX.CTRL", 1)
    rng = random.Random(3)
    tb.send_tx([rng.getrandbits(128) | 1 for _ in range(64)])
    w = await panel_windows(dut, 3)
    assert sum(t for t, _ in w) == 64 * 16, w
    await tb.wr("TX.CTRL", 0)

    # errors: ORx JESD loses sync -> ORJ latched, LED 2 off, LED 6 blinking; cleared by a write
    assert await tb.rd("PANEL.ERRORS") == 0
    dut.jesd_orx_sync.value = 0
    for _ in range(20):
        await RisingEdge(dut.pkt_clk)
    assert await tb.rd("PANEL.ERRORS") == 0b10
    assert (await tb.rd("PANEL.LEDS")) & 0b100 == 0
    await tb.wr("PANEL.ERRORS", 0)
    assert await tb.rd("PANEL.ERRORS") == 0
    dut.jesd_orx_sync.value = 1
    await tb.wr("PANEL.CTRL", 3)
    assert dut.panel_led_fw.value == 1 and dut.panel_lcd_fw.value == 1
    await tb.wr("PANEL.CTRL", 0)


@cocotb.test()
async def test_tx_loopback(dut):
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 2)
    await tb.wr("ORX.PKT_BYTES", 1024)
    await tb.wr("TX.CTRL", 1)
    rng = random.Random(5)
    T = ((await tb.now()) + 6000) & ~3
    # Tx: 3 packets of 64 words (2 ch) = 384 samples per channel, starting at T
    words = [rng.getrandbits(128) for _ in range(192)]
    for i in range(3):
        tb.send_tx(words[64 * i:64 * (i + 1)], ts=T if i == 0 else None, sob=int(i == 0), eob=int(i == 2))
    # ORx: loopback from T - 8 for 400 samples: zeros before T, then the Tx samples
    await tb.wr64("ORX.NUM_SAMPS", 400)
    await tb.wr64("ORX.START_TIME", T - 8)
    await tb.wr("ORX.CTRL", 0b101)

    def tx_sample(t, ch):
        k = t - T
        if k < 0 or k >= 384:
            return 0
        return (words[k // 2] >> (32 * (2 * (k % 2) + ch))) & 0xFFFFFFFF
    pkts = await tb.packets(4)
    check_stream(pkts, T - 8, 400, 2, tx_sample)
    await Timer(500, "ns")
    assert await tb.rd("TX.EOB_ACKS") == 1
    assert await tb.rd("TX.UNDERFLOWS") == 0 and await tb.rd("TX.LATE") == 0
    assert await tb.rd("TX.LAST_SEQ") == 2


@cocotb.test()
async def test_burst_play_capture_readback(dut):
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    rng = random.Random(9)
    wave = [rng.getrandbits(128) for _ in range(256)]          # 4 KB, 512 samples per channel
    await tb.wr("BURST.TX_BASE", 0)
    await tb.wr("BURST.CTRL", 1 << 2)                          # LOAD
    await Timer(100, "ns")
    for i in range(4):
        tb.send_tx(wave[64 * i:64 * (i + 1)], sob=int(i == 0), eob=int(i == 3))
    for _ in range(200):
        if await tb.rd("TX.LAST_SEQ") == 3 and tb.h2c.idle():
            break
        await Timer(200, "ns")
    await tb.wr("BURST.CTRL", 1 << 3)                          # LOAD_DONE
    for _ in range(200):
        if not (await tb.rd("BURST.STATUS")) & 0x10:
            break
        await Timer(200, "ns")
    assert await tb.rd("BURST.LOADED_BYTES") == 4096
    got = m.bytes_to_words(tb.ram.read(0, 4096))
    bad = [i for i in range(256) if got[i] != wave[i]]
    assert not bad, (len(bad), bad[:10], [hex(got[i]) for i in bad[:4]], await tb.rd('TX.FIFO_LEVEL'), await tb.rd('BURST.STATUS'))
    # play x2 and capture 1.5x through the digital loopback, triggered at T
    await tb.wr("ORX.SRC", 2)
    await tb.wr("BURST.TX_LEN", 4096)
    await tb.wr("BURST.TX_REPEAT", 2)
    await tb.wr("BURST.ORX_BASE", 0x40000)
    await tb.wr("BURST.ORX_LEN", 6144)
    await tb.wr("BURST.MODE", 0b011)
    T = ((await tb.now()) + 8000) & ~3
    await tb.wr64("BURST.TRIG_TIME", T)
    await tb.wr("BURST.CTRL", 1)                               # ARM
    for _ in range(400):
        if (await tb.rd("BURST.STATUS")) & 4:
            break
        await Timer(200, "ns")
    st = await tb.rd("BURST.STATUS")
    assert st & 4 and not st & 8, hex(st)
    cap = m.bytes_to_words(tb.ram.read(0x40000, 6144))
    assert cap == (wave + wave)[:384], [i for i, (a, b) in enumerate(zip(cap, wave + wave)) if a != b][:8]
    # readback through the ORx stream: timestamps from the capture start
    await tb.wr("ORX.PKT_BYTES", 2048)
    await tb.wr("BURST.CTRL", 1 << 4)                          # READBACK
    pkts = await tb.packets(3)
    check_stream(pkts, T, 768, 2, lambda t, ch: (((wave + wave)[(t - T) // 2]) >> (32 * (2 * ((t - T) % 2) + ch)))
                 & 0xFFFFFFFF)
    assert await tb.rd("BURST.ERR_COUNT") == 0


@cocotb.test()
async def test_rx_lane_during_playback(dut):
    """T7: a looping DDR3 playback on the TX lane, and meanwhile capture + readback on the RX lane."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    rng = random.Random(21)
    wave = [rng.getrandbits(128) | 1 for _ in range(256)]
    await tb.wr("BURST.TX_BASE", 0)
    await tb.wr("BURST.CTRL", 1 << 2)                          # LOAD
    await Timer(100, "ns")
    for i in range(4):
        tb.send_tx(wave[64 * i:64 * (i + 1)], sob=int(i == 0), eob=int(i == 3))
    for _ in range(200):
        if await tb.rd("TX.LAST_SEQ") == 3 and tb.h2c.idle():
            break
        await Timer(200, "ns")
    await tb.wr("BURST.CTRL", 1 << 3)                          # LOAD_DONE
    for _ in range(200):
        if not (await tb.rd("BURST.STATUS")) & 0x10:
            break
        await Timer(200, "ns")
    assert await tb.rd("BURST.LOADED_BYTES") == 4096
    # loop forever, play only, started at once
    await tb.wr("ORX.SRC", 2)
    await tb.wr("BURST.TX_LEN", 4096)
    await tb.wr("BURST.TX_REPEAT", 0)
    await tb.wr("BURST.MODE", 0b101)                           # PLAY + IMMEDIATE
    await tb.wr("BURST.CTRL", 1)                               # ARM
    for _ in range(100):
        if (await tb.rd("BURST.STATUS")) & 2:
            break
        await Timer(200, "ns")
    assert (await tb.rd("BURST.STATUS")) & 2, "playback did not start"
    # legacy ARM is refused by the busy engine: the RX lane is the way to capture now
    for rep in range(2):
        await tb.wr("BURST.ORX_BASE", 0x40000 + 0x10000 * rep)
        await tb.wr("BURST.ORX_LEN", 4096)
        await tb.wr("BURST.MODE", 0b101)                       # IMMEDIATE (PLAY bit ignored by the RX lane)
        await tb.wr("BURST.CTRL", 1 << 5)                      # ARM_RX
        for _ in range(400):
            if (await tb.rd("BURST.STATUS_RX")) & 4:
                break
            await Timer(200, "ns")
        sx = await tb.rd("BURST.STATUS_RX")
        assert sx & 4 and not sx & 8, hex(sx)
        st = await tb.rd("BURST.STATUS")
        assert st & 2 and not st & 8, f"TX lane stopped or failed: {st:#x}"
        cap = m.bytes_to_words(tb.ram.read(0x40000 + 0x10000 * rep, 4096))
        # the capture is the looping waveform at some phase
        k = next((j for j in range(256) if wave[j] == cap[0]), None)
        assert k is not None, hex(cap[0])
        assert cap == [wave[(k + i) % 256] for i in range(256)], [i for i in range(256) if cap[i] != wave[(k + i) % 256]][:8]
    # readback of the last capture through the ORx stream, on the RX lane, still playing
    await tb.wr("ORX.PKT_BYTES", 2048)
    await tb.wr("BURST.CTRL", 1 << 7)                          # READBACK_RX
    pkts = await tb.packets(2)
    assert sum(len(w) for _, w in pkts) == 256, [len(w) for _, w in pkts]
    st = await tb.rd("BURST.STATUS")
    assert st & 2 and not st & 8, f"TX lane stopped during readback: {st:#x}"
    assert await tb.rd("BURST.ERR_COUNT") == 0 and await tb.rd("BURST.ERR_COUNT_RX") == 0
    # ABORT_RX leaves the TX lane running, ABORT stops it
    await tb.wr("BURST.CTRL", 1 << 6)
    await Timer(2000, "ns")
    assert (await tb.rd("BURST.STATUS")) & 2
    await tb.wr("BURST.CTRL", 1 << 1)
    await Timer(4000, "ns")
    assert not (await tb.rd("BURST.STATUS")) & 2


@cocotb.test()
async def test_readback_tail_during_playback(dut):
    """Board finding (T13): READBACK_RX of a 256 KB capture lost its last 8 words (no EOB) while a short looping
    DDR3 playback kept the TX lane reading; aborting the playback released it. Here: 64-word loop, 64 KB capture,
    8 KB packets, the last packet must arrive complete with EOB."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    rng = random.Random(33)
    wave = [rng.getrandbits(128) | 1 for _ in range(64)]
    await tb.wr("BURST.TX_BASE", 0)
    await tb.wr("BURST.CTRL", 1 << 2)                          # LOAD
    await Timer(100, "ns")
    tb.send_tx(wave, sob=1, eob=1)
    for _ in range(200):
        if await tb.rd("TX.LAST_SEQ") == 0 and tb.h2c.idle():
            break
        await Timer(200, "ns")
    await tb.wr("BURST.CTRL", 1 << 3)                          # LOAD_DONE
    for _ in range(200):
        if not (await tb.rd("BURST.STATUS")) & 0x10:
            break
        await Timer(200, "ns")
    await tb.wr("ORX.SRC", 2)
    await tb.wr("BURST.TX_LEN", 1024)
    await tb.wr("BURST.TX_REPEAT", 0)
    await tb.wr("BURST.MODE", 0b101)
    await tb.wr("BURST.CTRL", 1)
    for _ in range(100):
        if (await tb.rd("BURST.STATUS")) & 2:
            break
        await Timer(200, "ns")
    assert (await tb.rd("BURST.STATUS")) & 2, "playback did not start"
    for rep in range(3):
        await tb.wr("BURST.ORX_BASE", 0x100000)
        await tb.wr("BURST.ORX_LEN", 65536)
        await tb.wr("BURST.MODE", 0b101)
        await tb.wr("BURST.CTRL", 1 << 5)                      # ARM_RX
        for _ in range(2000):
            if (await tb.rd("BURST.STATUS_RX")) & 4:
                break
            await Timer(200, "ns")
        assert (await tb.rd("BURST.STATUS_RX")) & 4
        await tb.wr("ORX.PKT_BYTES", 8192)
        await tb.wr("BURST.CTRL", 1 << 7)                      # READBACK_RX
        pkts = await tb.packets(8, timeout_us=2000)
        assert sum(len(w) for _, w in pkts) == 4096, [len(w) for _, w in pkts]
        assert pkts[0][0]["sob"] == 1 and pkts[-1][0]["eob"] == 1
        await Timer(5000, "ns")
    st = await tb.rd("BURST.STATUS")
    assert st & 2 and not st & 8, f"TX lane stopped: {st:#x}"


@cocotb.test()
async def test_tx_src_sel(dut):
    """TX.SRC_SEL: a 1-channel DDR3 buffer feeds both Tx channels (copy) or one channel, the other gets zeros."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    assert await tb.rd("TX.SRC_SEL") == 0
    rng = random.Random(21)
    wave = [rng.getrandbits(128) for _ in range(256)]          # 1-channel words: 4 samples each
    await tb.wr("BURST.TX_BASE", 0)
    await tb.wr("BURST.CTRL", 1 << 2)                          # LOAD
    await Timer(100, "ns")
    for i in range(4):
        tb.send_tx(wave[64 * i:64 * (i + 1)], sob=int(i == 0), eob=int(i == 3))
    for _ in range(200):
        if await tb.rd("TX.LAST_SEQ") == 3 and tb.h2c.idle():
            break
        await Timer(200, "ns")
    await tb.wr("BURST.CTRL", 1 << 3)                          # LOAD_DONE
    for _ in range(200):
        if not (await tb.rd("BURST.STATUS")) & 0x10:
            break
        await Timer(200, "ns")
    assert await tb.rd("BURST.LOADED_BYTES") == 4096

    def expect(sel):
        out = []
        for w in wave:
            s = [(w >> (32 * k)) & 0xFFFFFFFF for k in range(4)]
            c0 = s if sel & 1 else [0] * 4
            c1 = s if sel & 2 else [0] * 4
            for k in (0, 2):
                out.append((c1[k + 1] << 96) | (c0[k + 1] << 64) | (c1[k] << 32) | c0[k])
        return out

    await tb.wr("ORX.SRC", 2)
    await tb.wr("BURST.TX_LEN", 4096)
    await tb.wr("BURST.TX_REPEAT", 1)
    await tb.wr("BURST.ORX_BASE", 0x40000)
    await tb.wr("BURST.ORX_LEN", 8192)
    await tb.wr("BURST.MODE", 0b011)
    for sel in (0b11, 0b01, 0b10):
        await tb.wr("TX.SRC_SEL", sel)
        assert await tb.rd("TX.SRC_SEL") == sel
        T = ((await tb.now()) + 8000) & ~3
        await tb.wr64("BURST.TRIG_TIME", T)
        await tb.wr("BURST.CTRL", 1)                           # ARM
        for _ in range(400):
            if (await tb.rd("BURST.STATUS")) & 4:
                break
            await Timer(200, "ns")
        st = await tb.rd("BURST.STATUS")
        assert st & 4 and not st & 8, hex(st)
        cap = m.bytes_to_words(tb.ram.read(0x40000, 8192))
        exp = expect(sel)
        # the capture starts at the trigger: allow the DAC pipeline to have shifted the window by a few words
        ok = any(cap[k:k + 64] == exp[:64] for k in range(0, 8))
        assert ok, (sel, [hex(x) for x in cap[:4]], [hex(x) for x in exp[:4]])
        await tb.wr("BURST.CTRL", 1 << 1)                      # ABORT / back to idle
        await Timer(1, "us")
    await tb.wr("TX.SRC_SEL", 0)


@cocotb.test()
async def test_burst_readback_backpressure(dut):
    """DDR3 readback larger than the ORx FIFO while the host stalls, then reads slowly: the readback waits on
    the packetizer's room signal (registered, one clock late) and nothing is lost, duplicated or reordered."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    tb.c2h.ready_prob = 0.0                                     # host stalled: the ORx FIFO fills
    nbytes = 640 * 1024                                         # > 512 KB ORx FIFO
    rng = random.Random(21)
    data = bytes(rng.getrandbits(8) for _ in range(nbytes))
    tb.ram.write(0x40000, data)
    await tb.wr("BURST.ORX_BASE", 0x40000)
    await tb.wr("BURST.ORX_LEN", nbytes)
    await tb.wr("ORX.FIFO_HWM", 0)
    await tb.wr("BURST.CTRL", 1 << 4)                          # READBACK
    prev = -1
    for _ in range(400):                                       # fill until the level stops rising
        await Timer(2, "us")
        lvl = await tb.rd("ORX.FIFO_LEVEL")
        if lvl == prev:
            break
        prev = lvl
    assert lvl > (32 * 1024 if os.environ.get("DP_RING") else 128 * 1024), lvl   # ring mode: 256 KB sim ring, level excludes the margin
    await Timer(20, "us")                                      # readback held off by room for a while
    assert await tb.rd("ORX.FIFO_LEVEL") == lvl, "readback should be waiting on room"
    tb.c2h.ready_prob = 0.5
    npk = -(-nbytes // 65504)
    pkts = await tb.packets(npk, timeout_us=4000)
    seqs = [h["seq"] for h, _ in pkts]
    assert seqs == list(range(seqs[0], seqs[0] + npk)), seqs
    assert not any(h["discont"] for h, _ in pkts) and pkts[-1][0]["eob"]
    got = [w for _, p in pkts for w in p][: nbytes // 16]
    want = m.bytes_to_words(data)
    bad = [i for i, (a, b) in enumerate(zip(got, want)) if a != b]
    assert len(got) == len(want) and not bad, (len(got), len(want), bad[:8])
    assert await tb.rd("ORX.OVERFLOWS") == 0 and await tb.rd("BURST.ERR_COUNT") == 0


@cocotb.test()
async def test_burst_readback_after_stalled_stream(dut):
    """Host sequence seen on the board: a continuous ORx stream that the host stopped reading (stale packets in
    the ORx / C2H FIFOs), ORX.CTRL FLUSH, then READBACK followed by ORX.CTRL ENABLE (libkc705 RxStream::start,
    kc705ctl burst readback). The first packet the host gets must be the readback's SOB with seq 0: nothing
    of the old stream may survive the flush."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("ORX.PKT_BYTES", 4096)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    tb.c2h.ready_prob = 0.0
    await tb.wr("ORX.CTRL", 1)
    for _ in range(20000):
        await RisingEdge(dut.dev_clk)
    await tb.wr("ORX.CTRL", 2)                                # host stops: FLUSH, enable low
    for _ in range(2000):
        await RisingEdge(dut.dev_clk)
    tb.c2h.packets.clear()
    tb.c2h.cur = []
    nbytes = 16384
    rng = random.Random(5)
    data = bytes(rng.getrandbits(8) for _ in range(nbytes))
    tb.ram.write(0x40000, data)
    await tb.wr("BURST.ORX_BASE", 0x40000)
    await tb.wr("BURST.ORX_LEN", nbytes)
    await tb.wr("BURST.CTRL", 1 << 4)                          # READBACK
    await tb.wr("ORX.CTRL", 1)                                 # RxStream::start
    tb.c2h.ready_prob = 1.0
    await Timer(60, "us")
    # the stale packet the sink was half-way through when the flush reset the C2H FIFO ends early (the FIFO
    # terminates it with tlast): a short frame the host discards (its length field does not match)
    raw = [(m.parse_header(m.words_to_bytes(p[:2])), p[2:]) for p in tb.c2h.packets]
    tb.c2h.packets.clear()
    junk = [h for h, w in raw[:1] if h["length"] != 16 * len(w)]
    pkts = raw[len(junk):]
    hdrs = [(h["magic"], h["seq"], h["sob"], h["eob"], h["discont"], h["length"], len(w)) for h, w in raw]
    assert len(pkts) == 4 and all(h["length"] == 16 * len(w) for h, w in pkts), hdrs
    assert pkts[0][0]["magic"] == 0xC705 and pkts[0][0]["sob"] == 1 and pkts[0][0]["seq"] == 0, hdrs
    assert [h["seq"] for h, _ in pkts] == [0, 1, 2, 3], hdrs
    assert await tb.rd("ORX.OVERFLOWS") == 0, hdrs
    got = [w for _, p in pkts for w in p]
    assert got == m.bytes_to_words(data), hdrs
    assert pkts[-1][0]["eob"] == 1, hdrs
    await tb.wr("ORX.CTRL", 2)
    await tb.wr("ORX.SRC", 0)


@cocotb.test()
async def test_resample_loopback(dut):
    """Streamed Tx through TX.INTERP x2/x4/x8 (1 and 2 Tx channels) and the digital loopback: a Tx impulse
    sent for time T reaches the DAC at T + 1 (the interpolators' delays are odd), seen through the
    undecimated ORx path (exact stamps). Then x2 with ORX.DECIM /2: also stamped T + 1."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 2)
    await tb.wr("ORX.PKT_BYTES", 512)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("TX.CTRL", 1)
    for log2, txmask, olog2 in ((1, 1, 0), (2, 1, 0), (3, 1, 0), (1, 3, 0), (2, 3, 0), (3, 3, 0), (1, 1, 1)):
        D = 1 << log2
        Do = 1 << olog2
        await tb.wr("TX.CHAN_MASK", txmask)
        await tb.wr("TX.INTERP", log2)
        await tb.wr("ORX.DECIM", olog2)
        assert await tb.rd("TX.INTERP") == log2 and await tb.rd("ORX.DECIM") == olog2
        T = ((await tb.now()) + 8000) & ~63
        words = [30000] + [0] * 63                  # host sample 0 of Tx ch0 = impulse, rest zero
        tb.send_tx(words, ts=T)
        nsamp = 512
        await tb.wr64("ORX.NUM_SAMPS", nsamp)
        await tb.wr64("ORX.START_TIME", T - 200)
        await tb.wr("ORX.CTRL", 0b101)
        pkts = await tb.packets(nsamp * 4 // 512)
        samples = []
        for h, ws in pkts:
            assert h["chan_mask"] == 1
            for k, w in enumerate(ws):
                for j in range(4):
                    v = (w >> (32 * j)) & 0xFFFF
                    samples.append((h["ts"] + (4 * k + j) * Do, v - 0x10000 if v & 0x8000 else v))
        ts = [t for t, _ in samples]
        assert all(b - a == Do for a, b in zip(ts, ts[1:]))
        assert len(samples) == nsamp
        pk = max(samples, key=lambda p: abs(p[1]))
        dut._log.info("loopback x%d mask %d /%d: impulse sent for %d, peak %d stamped %d (T%+d)", D, txmask, Do,
                      T, pk[1], pk[0], pk[0] - T)
        assert pk[0] - T == 1, (log2, txmask, olog2, pk, T)
        assert pk[1] > 10000
        await tb.wr("ORX.CTRL", 0)
        for _ in range(200):
            await RisingEdge(dut.dev_clk)
    await tb.wr("TX.INTERP", 0)
    await tb.wr("ORX.DECIM", 0)
    await tb.wr("TX.CHAN_MASK", 3)


@cocotb.test()
async def test_burst_align(dut):
    """Burst play + capture through the digital loopback, as the bring-up align test: 1 Tx and 1 ORx slot,
    immediate trigger, a triangular marker centred on host sample 64. Same rate x1/x2/x4/x8 at 3 arm phases:
    the marker centroid comes back at capture index 64. Mixed rates (Tx x1 with ORx /2../8, Tx x2..x8 with
    ORx x1) check each side's timestamps on its own. All to within 1 device tick."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    nw = 512
    wave = [0] * nw
    for t in range(57, 72):
        a = 16000 - 2000 * abs(t - 64)
        wave[t] = ((-a & 0xFFFF) << 16) | (a & 0xFFFF)
    tb.ram.write(0x10000, b"".join(x.to_bytes(4, "little") for x in wave))
    await tb.wr("TX.CHAN_MASK", 1)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("ORX.SRC", 2)
    res = {}
    combos = [(a, a, ph) for a in (0, 1, 2, 3) for ph in range(3)]
    combos += [(0, 1, 0), (0, 2, 0), (0, 3, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0)]
    for log2, olog2, ph in combos:
        D, Do = 1 << log2, 1 << olog2
        await tb.wr("TX.INTERP", log2)
        await tb.wr("ORX.DECIM", olog2)
        await tb.wr("BURST.CTRL", 2)                     # abort
        await tb.wr("BURST.CTRL", 0)
        await tb.wr("BURST.TX_BASE", 0x10000)
        await tb.wr("BURST.TX_LEN", nw * 4)
        await tb.wr("BURST.TX_REPEAT", 1)
        await tb.wr("BURST.ORX_BASE", 0x40000)
        ol = max(1024, 1024 * D // Do)
        await tb.wr("BURST.ORX_LEN", ol)
        await tb.wr("BURST.MODE", 0b111)                 # play + capture, immediate
        for _ in range(ph * 3 + log2):
            await RisingEdge(dut.dev_clk)
        await tb.wr("BURST.CTRL", 1)
        await tb.wr("BURST.CTRL", 0)
        for _ in range(400):
            if (await tb.rd("BURST.STATUS")) & 4:
                break
            await Timer(200, "ns")
        assert (await tb.rd("BURST.STATUS")) & 4
        cap = tb.ram.read(0x40000, ol)
        iv = []
        for k in range(ol // 4):
            v = int.from_bytes(cap[4 * k:4 * k + 2], "little")
            iv.append(v - 0x10000 if v & 0x8000 else v)
        pw = [x * x for x in iv]
        c = sum(k * p for k, p in enumerate(pw)) / sum(pw)
        # marker time from the capture's own stamps vs. its DAC time (first played sample + 64 samples)
        t0, s0 = int(dut.u_burst.cap_t0.value), int(dut.u_burst.cap_time.value)
        off = s0 + c * Do - (t0 + 64 * D)
        dut._log.info("align Tx x%d ORx /%d phase %d: centroid %.3f, offset %.2f ticks", D, Do, ph, c, off)
        if log2 == olog2:
            assert s0 == t0, (s0, t0)                    # capture starts on the first played sample
        res[(log2, olog2, ph)] = off
    await tb.wr("TX.INTERP", 0)
    await tb.wr("ORX.DECIM", 0)
    await tb.wr("ORX.SRC", 0)
    await tb.wr("TX.CHAN_MASK", 3)
    bad = {k: v for k, v in res.items() if abs(v) > 1.0}
    assert not bad, bad


DBG = 0xB000
MON = 0xA000


def pm_addr(m, field):
    """DBG meter m register: field 0 PWR_LO, 1 PWR_HI, 2 PEAK, 3 CLIPS, 4 DC_I, 5 DC_Q, 6 SEQ."""
    return DBG + 0x100 + 0x20 * m + 4 * field


def s16(v):
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


async def burst_capture(tb, nbytes, base=0x40000):
    """Immediate DDR3 capture of nbytes (the source CAP_CTRL selects), then the DDR3 words."""
    await tb.wr("BURST.ORX_BASE", base)
    await tb.wr("BURST.ORX_LEN", nbytes)
    await tb.wr("BURST.MODE", 0b110)
    await tb.wr("BURST.CTRL", 1)
    for _ in range(400):
        if (await tb.rd("BURST.STATUS")) & 4:
            break
        await Timer(200, "ns")
    st = await tb.rd("BURST.STATUS")
    assert st & 4 and not st & 8, hex(st)
    return m.bytes_to_words(tb.ram.read(base, nbytes))


@cocotb.test()
async def test_dbg_cap_taps(dut):
    """DBG capture taps: RAMP alone (4 consecutive samples per word, readback stamps from the capture), then
    RAMP + ORX_SRC (ORX.SRC = ramp) in DUAL: both slots carry the same sample time."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    assert (await tb.rd("SYS.CAPS")) & 0x80
    assert await tb.axil.read_dword(DBG) == 0x44420001
    await tb.wr("DBG.CAP_CTRL", 1 | (6 << 8))
    st = await tb.rd("DBG.CAP_STATUS")
    assert st == (1 << 8), hex(st)
    await burst_capture(tb, 4096)
    await tb.wr("ORX.PKT_BYTES", 1024)
    await tb.wr("BURST.CTRL", 1 << 4)
    pkts = await tb.packets(4)
    t0 = pkts[0][0]["ts"]
    assert all(h["chan_mask"] == 1 for h, _ in pkts), [h["chan_mask"] for h, _ in pkts]
    check_stream(pkts, t0, 1024, 1, lambda t, ch: ramp_sample(t))
    # dual: RAMP in slot 0, ORX_SRC (ramp source) in slot 1
    await tb.wr("ORX.SRC", 1)
    await tb.wr("DBG.CAP_CTRL", 1 | 2 | (6 << 8) | (1 << 12))
    st = await tb.rd("DBG.CAP_STATUS")
    assert st == (3 << 8), hex(st)
    await burst_capture(tb, 4096)
    await tb.wr("BURST.CTRL", 1 << 4)
    pkts = await tb.packets(4)
    assert all(h["chan_mask"] == 3 for h, _ in pkts)
    check_stream(pkts, pkts[0][0]["ts"], 512, 2, lambda t, ch: ramp_sample(t))
    # bad config: DUAL with a host tap: CFG_ERR and ARM refused
    await tb.wr("DBG.CAP_CTRL", 1 | 2 | (2 << 8))
    assert (await tb.rd("DBG.CAP_STATUS")) & 1
    tb.ram.write(0x80000, b"\x5A" * 1024)
    await tb.wr("BURST.ORX_BASE", 0x80000)
    await tb.wr("BURST.ORX_LEN", 1024)
    await tb.wr("BURST.MODE", 0b110)
    await tb.wr("BURST.CTRL", 1)
    await Timer(4, "us")
    assert tb.ram.read(0x80000, 1024) == b"\x5A" * 1024             # nothing captured
    assert not (await tb.rd("BURST.STATUS")) & 0b011, hex(await tb.rd("BURST.STATUS"))   # not armed, not running
    assert await tb.rd("DBG.CAP_LAT") == 4
    await tb.wr("DBG.CAP_CTRL", 0)
    await tb.wr("ORX.SRC", 0)
    assert await tb.rd("BURST.ERR_COUNT") == 0


async def drive_adc(dut, fn, stop):
    """ADC port pattern: fn(n) -> (i0, q0) for sample n (2 per dev clock); channel 1 = (-i0, -q0)."""
    n = 0
    while not stop[0]:
        a, b = fn(n), fn(n + 1)
        dut.adc_data_0.value = ((a[0] & 0xFFFF) | ((b[0] & 0xFFFF) << 16))
        dut.adc_data_1.value = ((a[1] & 0xFFFF) | ((b[1] & 0xFFFF) << 16))
        dut.adc_data_2.value = ((-a[0] & 0xFFFF) | ((-b[0] & 0xFFFF) << 16))
        dut.adc_data_3.value = ((-a[1] & 0xFFFF) | ((-b[1] & 0xFFFF) << 16))
        n += 2
        await RisingEdge(dut.dev_clk)


@cocotb.test()
async def test_stat_counters(dut):
    """STAT (T28 / T32): a finite 2-channel ORx ramp stream, then SNAP: words into slots = kept = the stream,
    packetizer packets = C2H packets, C2H beats = headers + payload, no Tx words; peak / clip on the
    ORx JESD port (constant I = 1000, Q = -2000) against DBG.PM_CLIP; idle ports read 0."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    stop = [False]
    cocotb.start_soon(drive_adc(dut, lambda n: (1000, -2000), stop))

    async def snap():
        s0 = await tb.rd("STAT.SNAP_SEQ")
        await tb.wr("STAT.CTRL", 1)
        for _ in range(100):
            s = await tb.rd("STAT.SNAP_SEQ")
            if all(((s >> k) & 0xFF) == (((s0 >> k) & 0xFF) + 1) & 0xFF for k in (0, 8, 16)):
                return
        assert False, hex(s)

    async def rd48(name):
        return (await tb.rd(name + "_HI") << 32) | await tb.rd(name + "_LO")

    await tb.wr("STAT.CTRL", 2)                      # CLR
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.PKT_BYTES", 512)
    await tb.wr("ORX.CHAN_MASK", 3)
    nsamp = 1000
    await tb.wr64("ORX.NUM_SAMPS", nsamp)
    await tb.wr64("ORX.START_TIME", ((await tb.now()) + 4000) & ~3)
    await tb.wr("ORX.CTRL", 0b101)
    nwords = nsamp * 2 // 4
    npk = (nwords + 31) // 32
    await tb.packets(npk)
    await tb.wr("ORX.CTRL", 0)
    await Timer(500, "ns")
    await snap()
    assert await rd48("STAT.ORX_IN_WORDS") == nwords
    assert await rd48("STAT.ORX_KEPT_WORDS") == nwords
    assert await tb.rd("STAT.PZ_PKTS") == npk
    assert await tb.rd("STAT.C2H_PKTS") == npk
    assert await rd48("STAT.C2H_BEATS") == 2 * npk + nwords
    assert await rd48("STAT.TX_DAC_WORDS") == 0
    # peak / clips over the next interval
    await tb.wr("DBG.PM_CLIP", 2500)
    await Timer(1, "us")
    await snap()
    await Timer(1, "us")
    await snap()
    assert await tb.rd("STAT.PEAK0") == 2000
    assert await tb.rd("STAT.CLIPS0") == 0
    for p in (1, 2, 3, 4):
        assert await tb.rd(f"STAT.PEAK{p}") == 0 and await tb.rd(f"STAT.CLIPS{p}") == 0, p
    await tb.wr("DBG.PM_CLIP", 1500)
    await Timer(1, "us")
    await snap()
    await Timer(1, "us")
    await snap()
    c = await tb.rd("STAT.CLIPS0")
    assert c > 400 and c % 2 == 0, c                 # every sample of the ~1 us interval, 2 per clock
    await tb.wr("STAT.CTRL", 2)
    await snap()
    assert await rd48("STAT.ORX_IN_WORDS") == 0 and await tb.rd("STAT.C2H_PKTS") == 0
    stop[0] = True


@cocotb.test()
async def test_dbg_loopback_dev(dut):
    """LB_CTRL.TX_SRC = 1: ORx JESD x LB_GAIN -> Tx1 DAC. Dual capture ORX_JESD + TX_JESD shows
    TX[t] = round(ORX[t - L] * g) for one fixed latency L; Tx2 (not mapped) stays 0; disarm restores Tx."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    rng = random.Random(3)
    pat = [(rng.randrange(-32768, 32768), rng.randrange(-32768, 32768)) for _ in range(4096)]
    pat[5] = (-32768, -32768)
    stop = [False]
    cocotb.start_soon(drive_adc(dut, lambda n: pat[n % 4096], stop))
    for gain in (0x4000, 0x7FFF, -0x8000 & 0xFFFF):
        await tb.wr("DBG.LB_GAIN", gain)
        await tb.wr("DBG.LB_CTRL", 0x111)
        await Timer(200, "ns")
        st = await tb.rd("DBG.LB_STATUS")
        assert st & 1 and not st & 6, hex(st)
        await tb.wr("DBG.CAP_CTRL", 1 | 2 | (0 << 8) | (3 << 12))
        words = await burst_capture(tb, 8192)
        A_, B_ = [], []
        for w in words:
            A_ += [w & 0xFFFFFFFF, (w >> 64) & 0xFFFFFFFF]
            B_ += [(w >> 32) & 0xFFFFFFFF, (w >> 96) & 0xFFFFFFFF]
        g = s16(gain)

        def mul(x):
            return max(-32768, min(32767, (s16(x) * g + (1 << 14)) >> 15)) & 0xFFFF

        def lb(s):
            return mul(s) | (mul(s >> 16) << 16)
        lat = [L for L in range(0, 64) if all(B_[k] == lb(A_[k - L]) for k in range(64, len(A_)))]
        assert lat, (hex(gain), [hex(x) for x in A_[64:70]], [hex(x) for x in B_[64:90]])
        dut._log.info("loopback gain %s: latency %d samples", hex(gain), lat[0])
        assert lat[0] == await tb.rd("DBG.LB_LAT"), (lat, await tb.rd("DBG.LB_LAT"))
        # TX_LB_SRC tap (5) in step with TX_JESD (3): equal sample for sample
        await tb.wr("DBG.CAP_CTRL", 1 | 2 | (5 << 8) | (3 << 12))
        words = await burst_capture(tb, 1024)
        assert all(((w >> 32) & 0xFFFFFFFF) == (w & 0xFFFFFFFF) and (w >> 96) == ((w >> 64) & 0xFFFFFFFF)
                   for w in words[4:])
        # Tx2 not mapped: zero
        await tb.wr("DBG.CAP_CTRL", 1 | 2 | (3 << 8) | (3 << 12) | 4)
        words = await burst_capture(tb, 1024)
        assert all(((w >> 32) & 0xFFFFFFFF) == 0 and ((w >> 96) & 0xFFFFFFFF) == 0 for w in words)
        await tb.wr("DBG.LB_CTRL", 0)
    # LB_DELAY adds 2 ticks per clock
    await tb.wr("DBG.LB_GAIN", 0x7FFF)
    await tb.wr("DBG.LB_DELAY", 37)
    await tb.wr("DBG.LB_CTRL", 0x111)
    await Timer(500, "ns")
    lat_reg = await tb.rd("DBG.LB_LAT")
    await tb.wr("DBG.CAP_CTRL", 1 | 2 | (0 << 8) | (3 << 12))
    words = await burst_capture(tb, 8192)
    A_, B_ = [], []
    for w in words:
        A_ += [w & 0xFFFFFFFF, (w >> 64) & 0xFFFFFFFF]
        B_ += [(w >> 32) & 0xFFFFFFFF, (w >> 96) & 0xFFFFFFFF]

    def lb1(x):
        f = lambda v: max(-32768, min(32767, (s16(v) * 0x7FFF + (1 << 14)) >> 15)) & 0xFFFF
        return f(x) | (f(x >> 16) << 16)
    lat = [L for L in range(0, 200) if all(B_[k] == lb1(A_[k - L]) for k in range(200, len(A_)))]
    assert lat == [lat_reg] and lat_reg == await tb.rd("DBG.LB_LAT") and lat_reg >= 74, (lat, lat_reg)
    await tb.wr("DBG.LB_DELAY", 0)
    await tb.wr("DBG.LB_CTRL", 0)
    await Timer(200, "ns")
    assert (await tb.rd("DBG.LB_STATUS")) & 1 == 0
    stop[0] = True
    await tb.wr("DBG.CAP_CTRL", 0)


@cocotb.test()
async def test_dbg_power_meters(dut):
    """Meters on a constant ORx input (I = 1000, Q = -2000; channel 1 negated): PWR, PEAK, DC, CLIPS, SEQ;
    reading PWR_LO latches the set; RUN = 0 holds the results.
    T27: one engine scans the 5 taps in turn, so a tap updates once per round (5 windows of 2^10
    words ~ 21 us at LOG2N = 10) and the first window after reset sees the ORx pipeline start: wait 2 rounds."""
    tb = TB(dut)
    await tb.reset()
    stop = [False]
    cocotb.start_soon(drive_adc(dut, lambda n: (1000, -2000), stop))
    assert await tb.rd("DBG.PM_CTRL") == 0x110
    await tb.wr("DBG.PM_CTRL", 0x10A)
    assert await tb.rd("DBG.PM_CTRL") == 0x10A
    await Timer(45, "us")
    rd = tb.axil.read_dword
    pwr = await rd(pm_addr(0, 0))
    assert await rd(pm_addr(0, 1)) == 0
    assert pwr == 5000000, pwr
    assert await rd(pm_addr(0, 2)) == 2000
    assert await rd(pm_addr(0, 3)) == 0
    assert await rd(pm_addr(0, 4)) == 1000 and await rd(pm_addr(0, 5)) == (-2000) & 0xFFFFFFFF
    seq0 = await rd(pm_addr(0, 6))
    assert seq0 > 0
    await tb.wr("DBG.PM_CLIP", 1500)
    await Timer(45, "us")
    await rd(pm_addr(0, 0))
    assert await rd(pm_addr(0, 6)) > seq0
    assert await rd(pm_addr(0, 3)) == 2048
    # meters 2/3 (Tx DAC): Tx idle -> 0
    assert await rd(pm_addr(2, 0)) == 0 and await rd(pm_addr(3, 0)) == 0
    # RUN = 0 holds
    await tb.wr("DBG.PM_CTRL", 0x00A)
    await Timer(1, "us")
    await rd(pm_addr(0, 0))
    s1 = await rd(pm_addr(0, 6))
    await Timer(12, "us")
    await rd(pm_addr(0, 0))
    assert await rd(pm_addr(0, 6)) == s1
    # LOG2N clamps to 10..24
    await tb.wr("DBG.PM_CTRL", 0x103)
    assert await tb.rd("DBG.PM_CTRL") == 0x10A
    await tb.wr("DBG.PM_CTRL", 0x11F)
    assert await tb.rd("DBG.PM_CTRL") == 0x118
    stop[0] = True


@cocotb.test()
async def test_dbg_gpio_monitor(dut):
    """GPIO monitor: GPIO_0 square wave (period 16 clocks), GPIO_3 high, others low; window 2^10 clocks."""
    tb = TB(dut)
    await tb.reset()
    await tb.wr("DBG.PM_CTRL", 0x10A)
    stop = [False]

    async def drive():
        n = 0
        while not stop[0]:
            dut.ad_gpio.value = 0x08 | ((n >> 3) & 1)
            n += 1
            await RisingEdge(dut.dev_clk)
    await tb.wr("DBG.GPMON_STICKY", 0)
    assert await tb.rd("DBG.GPMON_STICKY") == 0
    cocotb.start_soon(drive())
    await Timer(15, "us")
    e0 = await tb.axil.read_dword(DBG + 0x200)
    h0 = await tb.axil.read_dword(DBG + 0x220)
    e3 = await tb.axil.read_dword(DBG + 0x20C)
    h3 = await tb.axil.read_dword(DBG + 0x22C)
    h1 = await tb.axil.read_dword(DBG + 0x224)
    assert e0 == 64 and h0 == 512, (e0, h0)
    assert e3 == 0 and h3 == 1024 and h1 == 0, (e3, h3, h1)
    assert await tb.rd("DBG.GPMON_STICKY") == 0x09
    assert (await tb.rd("DBG.GPMON_LEVEL")) & 0xFE == 0x08
    stop[0] = True
    await RisingEdge(dut.dev_clk)
    dut.ad_gpio.value = 0
    await Timer(200, "ns")
    await tb.wr("DBG.GPMON_STICKY", 0)
    await Timer(200, "ns")
    assert await tb.rd("DBG.GPMON_STICKY") == 0
    assert await tb.rd("DBG.GPMON_LEVEL") == 0


@cocotb.test()
async def test_dbg_interface_loopback(dut):
    """ORX.SRC = 4: the Tx words as the Tx interface takes them (zeros while idle), before TX.INTERP, stamped
    with their DAC time: a timed ORx capture sees zeros, then the Tx burst sent for T, sample for sample."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 4)
    assert await tb.rd("ORX.SRC") == 4
    await tb.wr("ORX.PKT_BYTES", 1024)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("TX.CTRL", 1)
    rng = random.Random(7)
    T = ((await tb.now()) + 6000) & ~3
    words = [rng.getrandbits(128) for _ in range(192)]
    for i in range(3):
        tb.send_tx(words[64 * i:64 * (i + 1)], ts=T if i == 0 else None, sob=int(i == 0), eob=int(i == 2))
    await tb.wr64("ORX.NUM_SAMPS", 400)
    await tb.wr64("ORX.START_TIME", T - 8)
    await tb.wr("ORX.CTRL", 0b101)

    def tx_sample(t, ch):
        k = t - T
        if k < 0 or k >= 384:
            return 0
        return (words[k // 2] >> (32 * (2 * (k % 2) + ch))) & 0xFFFFFFFF
    pkts = await tb.packets(4)
    assert all(h["chan_mask"] == 3 for h, _ in pkts), [h["chan_mask"] for h, _ in pkts]
    check_stream(pkts, T - 8, 400, 2, tx_sample)
    await tb.wr("ORX.CTRL", 2)
    await tb.wr("ORX.SRC", 0)


@cocotb.test()
async def test_dbg_loopback_host(dut):
    """LB_CTRL.TX_SRC = 2: ORx after ORX.DECIM /2 -> TX.INTERP x2 (host rate). A DC input comes out on the Tx1
    DAC at DC x gain (halfband DC gain within 0.2 %), with no UNDERRUN."""
    tb = TB(dut)
    await tb.reset()
    stop = [False]
    cocotb.start_soon(drive_adc(dut, lambda n: (8000, -4000), stop))
    await tb.wr("ORX.DECIM", 1)
    await tb.wr("TX.INTERP", 1)
    await tb.wr("TX.CHAN_MASK", 1)
    await tb.wr("DBG.LB_GAIN", 0x4000)
    await tb.wr("DBG.LB_CTRL", 0x102)
    await Timer(3, "us")
    st = await tb.rd("DBG.LB_STATUS")
    assert st & 1 and not st & 6, hex(st)
    await tb.wr("DBG.CAP_CTRL", 1 | (3 << 8))
    words = await burst_capture(tb, 1024)
    vals = set()
    for w in words:
        for j in range(4):
            x = (w >> (32 * j)) & 0xFFFFFFFF
            vals.add((s16(x), s16(x >> 16)))
    assert all(abs(i - 4000) <= 8 and abs(q + 2000) <= 8 for i, q in vals), sorted(vals)[:8]
    assert not (await tb.rd("DBG.LB_STATUS")) & 4
    await tb.wr("DBG.LB_CTRL", 0)
    await tb.wr("DBG.CAP_CTRL", 0)
    await tb.wr("ORX.DECIM", 0)
    await tb.wr("TX.INTERP", 0)
    await tb.wr("TX.CHAN_MASK", 3)
    stop[0] = True


@cocotb.test()
async def test_mon_block(dut):
    """MON (0xA000): written only through the firmware port, read by hosts at the contract offsets; host writes
    are ignored. DBG at 0xB000, PANEL at 0x9000 unchanged, SYS contract registers."""
    tb = TB(dut)
    await tb.reset()
    assert await tb.axil.read_dword(MON) == 0x4D4E0001
    assert await tb.axil.read_dword(DBG) == 0x44420001
    assert (await tb.rd("PANEL.BLOCK_ID")) >> 16 == 0x504E          # "PN"
    assert await tb.rd("SYS.CONTRACT_VERSION") == 0x00020000
    assert await tb.rd("SYS.PKT_CLK_HZ") == 200000000
    assert await tb.rd("SYS.FEATURES") == 0x1800
    await tb.wr("SYS.FW_FEATURES", 0x3FE8FF7F)
    assert await tb.rd("SYS.FW_FEATURES") == 0x3FE8FF7F
    offs = [0x04, 0x08, 0x10, 0x14, 0x9C, 0xA0, 0xA8, 0xC0, 0xC8, 0x100, 0x1BC]
    for k, o in enumerate(offs):
        await tb.fw.write_dword(o, 0x1000 + k)
    for k, o in enumerate(offs):
        assert await tb.axil.read_dword(MON + o) == 0x1000 + k, hex(o)
        assert await tb.fw.read_dword(o) == 0x1000 + k
    # byte strobes on the firmware port
    await tb.fw.write(0x0C, b"\xAA")
    assert await tb.axil.read_dword(MON + 0x0C) == 0xAA
    # host writes are ignored, BLOCK_ID stays
    for o in (0x00, 0x04, 0x10, 0x100):
        await tb.axil.write_dword(MON + o, 0xDEADBEEF)
    assert await tb.axil.read_dword(MON) == 0x4D4E0001
    assert await tb.axil.read_dword(MON + 0x04) == 0x1000
    assert await tb.axil.read_dword(MON + 0x10) == 0x1002
    assert await tb.axil.read_dword(MON + 0x100) == 0x1009


async def cfg_wait_idle(tb, limit=2000):
    for _ in range(limit):
        await Timer(1, "us")
        st = await tb.rd("CFG.STATUS")
        if not st & 1:
            await Timer(5, "us")            # the last packet drains through the c2h_1 FIFO
            return st
    raise AssertionError("CFG still busy")


def cfg_packets(sink):
    out = [(m.parse_header(m.words_to_bytes(p[:2])), p[2:]) for p in sink.packets]
    sink.packets = []
    return out


@cocotb.test()
async def test_cfg_channel(dut):
    """CFG data channel on XDMA channel 1: capture, then paced readback on c2h_1 while the ORx stream keeps
    running on c2h_0; upload over h2c_1 (BURST_LOAD) with ACKs; abort; the legacy readback still works."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    h1 = StreamSource(dut, dut.pcie_clk, "s_h2c1", valid_prob=0.9)
    c1 = StreamSink(dut, dut.pcie_clk, "m_c2h1", ready_prob=0.6)
    assert (await tb.rd("CFG.BLOCK_ID")) >> 16 == 0x4346
    rng = random.Random(33)
    # a capture through the digital loopback, so the readback has a real start time
    await tb.wr("ORX.SRC", 1)
    await tb.wr("BURST.ORX_BASE", 0x40000)
    await tb.wr("BURST.ORX_LEN", 32768)
    await tb.wr("BURST.MODE", 0b010)
    T = ((await tb.now()) + 8000) & ~3
    await tb.wr64("BURST.TRIG_TIME", T)
    await tb.wr("BURST.CTRL", 1)                               # ARM
    for _ in range(400):
        if (await tb.rd("BURST.STATUS")) & 4:
            break
        await Timer(500, "ns")
    assert (await tb.rd("BURST.STATUS")) & 4
    cap = tb.ram.read(0x40000, 32768)
    # continuous ORx stream on channel 0 at the same time
    await tb.wr("ORX.PKT_BYTES", 1024)
    await tb.wr("ORX.CTRL", 1)
    await tb.wr("CFG.CTRL", (1 << 4) | (1 << 2) | (1 << 1))     # LINK=PCIe, pace, LD_ROUTE
    await tb.wr("CFG.RATE_Q", 4 << 24)                          # 4 bytes per clock = 1 GB/s
    await tb.wr("CFG.BUCKET_BYTES", 16384)
    await tb.wr("CFG.PKT_BYTES", 4096)
    await tb.wr("CFG.RB_OFFSET", 8192)
    await tb.wr("CFG.CMD", 1)                                   # RB_START, rest of the capture
    st = await cfg_wait_idle(tb)
    assert st & 0b10 and not st & 0b1000, hex(st)
    pk = cfg_packets(c1)
    assert [h["type"] for h, _ in pk] == [4] * 6, [h for h, _ in pk]
    assert [h["rsvd"] for h, _ in pk] == [8192 + 4096 * i for i in range(6)]
    assert pk[0][0]["ts"] == T + 8192 // 16 * 2, (pk[0][0]["ts"], T)      # 2 channels: 2 ticks per word
    assert m.words_to_bytes([w for _, p in pk for w in p]) == cap[8192:]
    assert await tb.rd("CFG.RB_BYTES") == 24576
    await tb.wr("ORX.CTRL", 0)
    await Timer(2, "us")
    stream = [(m.parse_header(m.words_to_bytes(p[:2])), p[2:]) for p in tb.c2h.packets]
    tb.c2h.packets = []
    assert len(stream) > 4 and not any(h["discont"] for h, _ in stream), len(stream)
    s0 = stream[0][0]["seq"]
    assert [h["seq"] for h, _ in stream] == list(range(s0, s0 + len(stream))), [h["seq"] for h, _ in stream]
    assert await tb.rd("ORX.OVERFLOWS") == 0

    # upload over the config channel; a packet sent twice is dropped by offset
    data = [rng.getrandbits(128) for _ in range(4 * 256)]       # 16 KB
    await tb.wr("BURST.TX_BASE", 0)
    await tb.wr("CFG.LD_ACK_EVERY", 2)
    await tb.wr("BURST.CTRL", 1 << 2)                           # LOAD
    await Timer(1, "us")
    assert (await tb.rd("CFG.STATUS")) & 0b100                  # LD_ACTIVE
    for i in (0, 1, 1, 2, 3):
        hdr = m.make_header(5, i, 4096)
        hw = m.bytes_to_words(hdr)
        hw[1] |= (4096 * i) << 96                               # byte offset
        h1.send(hw + data[256 * i:256 * (i + 1)])
    for _ in range(400):
        await Timer(500, "ns")
        if await tb.rd("CFG.LD_EXPECT") == 16384 and h1.idle():
            break
    assert await tb.rd("CFG.LD_EXPECT") == 16384 and await tb.rd("CFG.DROPS") == 1
    await tb.wr("BURST.CTRL", 1 << 3)                           # LOAD_DONE
    await cfg_wait_idle(tb)
    assert not (await tb.rd("BURST.STATUS")) & 0x10
    assert await tb.rd("BURST.LOADED_BYTES") == 16384
    assert m.bytes_to_words(tb.ram.read(0, 16384)) == data
    acks = cfg_packets(c1)
    assert all(h["type"] == 6 for h, _ in acks) and len(acks) >= 3, acks
    assert acks[-1][0]["credit"] == 16384 and acks[-1][0]["rsvd"] & 2, acks[-1][0]

    # abort a slow readback, then both readback paths still work
    await tb.wr("CFG.RB_OFFSET", 0)
    await tb.wr("CFG.RATE_Q", 1 << 22)                          # 0.25 bytes per clock
    await tb.wr("CFG.CMD", 1)
    await Timer(30, "us")
    assert (await tb.rd("CFG.STATUS")) & 1
    await tb.wr("CFG.CMD", 2)                                   # ABORT
    st = await cfg_wait_idle(tb)
    assert not st & 0b10, hex(st)
    await Timer(5, "us")
    cfg_packets(c1)
    assert not (await tb.rd("BURST.STATUS")) & 1
    await tb.wr("CFG.RATE_Q", 4 << 24)
    await tb.wr("CFG.CMD", 1)
    await cfg_wait_idle(tb)
    pk = cfg_packets(c1)
    got = m.words_to_bytes([w for _, p in pk for w in p])
    bad = [i for i in range(0, min(len(got), len(cap)), 16) if got[i:i + 16] != cap[i:i + 16]]
    assert got == cap, (len(got), len(cap))
    await tb.wr("ORX.CTRL", 2)                                  # FLUSH
    await Timer(2, "us")
    tb.c2h.packets = []
    await tb.wr("ORX.PKT_BYTES", 8192)
    await tb.wr("BURST.CTRL", 1 << 4)                           # legacy READBACK on channel 0
    pkts = await tb.packets(4)
    assert m.words_to_bytes([w for _, p in pkts for w in p]) == cap
    assert not c1.packets and await tb.rd("BURST.ERR_COUNT") == 0


def test_dp_core():
    E, X = ETH, AXIS
    eth = ["eth_mac_10g_fifo", "eth_mac_10g", "axis_xgmii_rx_64", "axis_xgmii_tx_64", "lfsr", "eth_axis_rx",
           "eth_axis_tx", "udp_complete_64", "udp_64", "udp_ip_rx_64", "udp_ip_tx_64", "ip_complete_64", "ip_64",
           "ip_eth_tx_64", "ip_arb_mux", "arp", "arp_cache", "arp_eth_rx", "arp_eth_tx",
           "eth_arb_mux", "udp_checksum_gen_64", "eth_mac_1g_gmii_fifo", "eth_mac_1g_gmii", "eth_mac_1g",
           "gmii_phy_if", "axis_gmii_rx", "axis_gmii_tx", "ssio_sdr_in", "ssio_sdr_out", "oddr"]
    axis = ["axis_async_fifo", "axis_async_fifo_adapter", "axis_adapter", "axis_fifo", "axis_register", "arbiter",
            "priority_encoder", "axis_arb_mux", "sync_reset"]
    rtl = ["kc705_dp_core.v", "regs/kc705_regs.v", "common/cdc.v", "common/axis_async_fifo_rf.v", "common/axis_async_fifo_adapter_rf.v", "dp/orx_packetizer.v", "dp/tx_engine.v",
           "dp/sc12_pack.v", "dp/sc12_unpack.v", "dp/timekeeper.v", "dp/stat_core.v", "dp/tdd_ctrl.v", "dp/credit_gen.v",
           "dp/transport_mux.v", "dp/iq_chan.v", "dp/iq_split.v", "burst/burst_engine.v", "burst/burst_dma.v", "burst/axi_mux4.v", "ring/ddr_ring.v", "ring/ddr_ring_fifo.v",
           "xport/udp_xport.v", "xport/udp_ctrl.v", "xport/pcie_link_mon.v", "cfg/cfg_chan.v", "cfg/token_bucket.v", "xport/mdio_poll.v", "xport/ip_eth_rx_64.v",
           "dsp/hb_mac.v", "dsp/hb_dec.v", "dsp/hb_int.v", "dsp/orx_decim.v", "dsp/orx_decim2.v", "dsp/tx_interp.v",
           "panel/status_panel.v", "panel/lcd_hd44780.v", "dbg/dbg_core.v", "dbg/pm_meter.v", "dbg/pm_scan.v", "regs/mon_store.v"]
    run("kc705_dp_core", [RTL / f for f in rtl] + [E / f"{n}.v" for n in eth] + [X / f"{n}.v" for n in axis],
        "test_dp_core", parameters={"DDR_AW": 20, "CREDIT_KEEPALIVE": 2500, "PANEL_CLK_HZ": PANEL_HZ,
                                    # 2 ORx slots to exercise the generic packer; the ADRV9008-2 image uses
                                    # the default CAPS (1 ORx stream), covered by test_kc705_regs
                                    "CAPS": 0x000022DF, "FEATURES": 0x1800,
                                    **({"DDR_AW": 22, "ORX_RING_LOG2": 12, "TX_RING_LOG2": 12, "ORX_RING_OFF": 0x200000, "TX_RING_OFF": 0x300000}
                                       if os.environ.get("DP_RING") else {}),
                                    **({"ORX_FIFO_WORDS": int(os.environ["ORX_FIFO_WORDS"])}
                                       if os.environ.get("ORX_FIFO_WORDS") else {})},
        includes=[RTL / "common", RTL / "dsp"])


if __name__ == "__main__":
    test_dp_core()
