# SPDX-License-Identifier: MIT
"""udp_xport with the 1GbE GMII MAC: DISCOVER (with the E1G words), register access, CFG port both ways."""
import struct

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge
from cocotbext.eth import GmiiFrame, GmiiSink, GmiiSource
from scapy.layers.inet import IP, UDP

import kc705model as m
import test_udp_xport as x
from tbutil import RTL, AXIS, ETH, StreamSink, StreamSource, run


class TB1G(x.TB):
    def __init__(self, dut):
        super().__init__(dut)
        cocotb.start_soon(Clock(dut.gmii_rx_clk, 8, unit="ns").start())
        cocotb.start_soon(Clock(dut.mii_tx_clk, 40, unit="ns").start())
        dut.gmii_rxd.value = 0
        dut.gmii_rx_dv.value = 0
        dut.gmii_rx_er.value = 0
        self.src = GmiiSource(dut.gmii_rxd, dut.gmii_rx_er, dut.gmii_rx_dv, dut.gmii_rx_clk)
        self.sink = GmiiSink(dut.gmii_txd, dut.gmii_tx_er, dut.gmii_tx_en, dut.gmii_tx_clk)
        for o in (self.src, self.sink):
            o.log.setLevel(30)

    async def reset(self):
        await super().reset()
        for _ in range(3000):                      # link speed detection settles on the first RX clock edges
            await RisingEdge(self.dut.clk)

    async def send(self, pkt):
        await self.src.send(GmiiFrame.from_payload(bytes(pkt)))


@cocotb.test()
async def test_1g(dut):
    tb = TB1G(dut)
    clk = cocotb.start_soon(Clock(dut.clk, 8, unit="ns").start())
    dut.s_axis_tvalid.value = 0
    dut.m_axis_tready.value = 1
    await tb.reset()
    for i, a in enumerate((0x04, 0x08, 0x14, 0x20, 0x24, 0x1C, 0x1004, 0xD018, 0x34, 0xD010, 0xD014, 0xD00C)):
        tb.ram.write_dword(a, 0x1000 + i)
    await tb.udp(x.CTRL, struct.pack("<5I", x.KCTL, (7 << 16) | 3, 0, 0, 0), dst_ip="255.255.255.255")
    p = await tb.recv()
    w = struct.unpack("<%dI" % (len(bytes(p[UDP].payload)) // 4), bytes(p[UDP].payload))
    assert p[IP].src == x.DEV_IP and list(w[5:17]) == [0x1000 + i for i in range(12)], [hex(v) for v in w]
    assert int(dut.gmii_speed.value) == 2
    await tb.ctrl(2, 0x200, 3, (11, 22, 33), seq=8)
    await tb.ctrl(1, 0x200, 3, seq=9)
    assert [tb.ram.read_dword(0x200 + 4 * i) for i in range(3)] == [11, 22, 33]
    # CFG port: 1440 bytes of payload each way (MTU 1500)
    sink = StreamSink(dut, dut.pkt_clk, "m_cfg", ready_prob=0.7)
    pay = [(k << 64) | k for k in range(90)]
    b = m.make_header(5, 0, 1440) + m.words_to_bytes(pay)
    await tb.udp(x.CFG_PORT, b)
    for _ in range(6000):
        if sink.packets:
            break
        await RisingEdge(dut.pkt_clk)
    assert sink.packets == [m.bytes_to_words(b)]
    src = StreamSource(dut, dut.pkt_clk, "s_cfg", valid_prob=0.8)
    outs = [m.make_header(4, k, 1440) + m.words_to_bytes(pay) for k in range(5)]
    for o in outs:
        src.send(m.bytes_to_words(o))
    for e in outs:
        p = await tb.recv()
        assert p[UDP].sport == x.CFG_PORT and p[UDP].dport == x.CFG_HPORT and bytes(p[UDP].payload) == e


def test_udp_1g():
    E, A = ETH, AXIS
    eth = ["eth_mac_1g_gmii_fifo", "eth_mac_1g_gmii", "eth_mac_1g", "gmii_phy_if", "axis_gmii_rx", "axis_gmii_tx",
           "ssio_sdr_in", "ssio_sdr_out", "oddr", "eth_mac_10g_fifo", "eth_mac_10g", "axis_xgmii_rx_64",
           "axis_xgmii_tx_64", "lfsr", "eth_axis_rx", "eth_axis_tx", "udp_complete_64", "udp_64", "udp_ip_rx_64",
           "udp_ip_tx_64", "ip_complete_64", "ip_64", "ip_eth_tx_64", "ip_arb_mux", "arp",
           "arp_cache", "arp_eth_rx", "arp_eth_tx", "eth_arb_mux", "udp_checksum_gen_64"]
    axis = ["axis_async_fifo", "axis_async_fifo_adapter", "axis_adapter", "axis_fifo", "arbiter",
            "priority_encoder"]
    run("udp_xport", [RTL / "xport" / f for f in ("udp_xport.v", "udp_ctrl.v", "ip_eth_rx_64.v")] +
        [E / f"{n}.v" for n in eth] + [A / f"{n}.v" for n in axis] +
        [RTL / "common" / "axis_async_fifo_rf.v", RTL / "common" / "axis_async_fifo_adapter_rf.v"], "test_udp_1g",
        parameters={"MAC_1G": 1, "HAS_DATA": 0, "DISC_EXT": 1})
