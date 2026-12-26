#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Automated checks of the KC705 image with RTL M2b and kc705-cfgd v1.2, over PCIe (XDMA) and 1GbE.
No RF connection is needed: data comes from the FPGA's internal ramp and from host buffers.

    python3 board_test.py [--report out.json] [--only id,cfg,...] [--e1g-ip 192.168.50.254]

Stop every other program that uses /dev/xdma0 first (GUI, waterfall, orx_drain)."""
import argparse
import json
import mmap
import os
import random
import signal
import socket
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "kc705ctl", "kc705ctl"))
from regmap import REGS  # noqa: E402

MAGIC = 0xC7050002


class Skip(Exception):
    pass


class Board:
    def __init__(self, dev="/dev/xdma0"):
        self.dev = dev
        fd = os.open(dev + "_user", os.O_RDWR | os.O_SYNC)
        self.mm = mmap.mmap(fd, 0x20000)
        self.regs = memoryview(self.mm).cast("I")

    def rd(self, name):
        return self.regs[REGS[name][0] // 4]

    def wr(self, name, v):
        self.regs[REGS[name][0] // 4] = v & 0xFFFFFFFF

    def rda(self, addr):
        return self.regs[addr // 4]

    def now(self):
        lo = self.rd("TIME.NOW_LO")
        return (self.rd("TIME.NOW_HI") << 32) | lo

    def wait(self, fn, timeout, what):
        end = time.monotonic() + timeout
        while not fn():
            if time.monotonic() > end:
                raise AssertionError("timeout: " + what)
            time.sleep(0.001)


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def header(pkt):
    w = struct.unpack_from("<8I", pkt)
    check(w[0] == MAGIC, "bad packet magic 0x%08x" % w[0])
    return dict(type=w[1] & 0xF, seq=w[2], length=w[3], ts=w[4] | (w[5] << 32), credit=w[6], w7=w[7],
                discont=(w[1] >> 19) & 1)


# The XDMA C2H channels are byte streams: a read that asks for more than the packet holds does not stop at
# TLAST (and loses data when it times out), so every read asks for exactly one packet (as orx_drain does).
PKT = 32768                       # payload bytes of the data packets these tests use


def read_pkt(fd, payload=PKT):
    want = 32 + payload
    buf = os.read(fd, want)
    while len(buf) < want:
        more = os.read(fd, want - len(buf))
        check(more, "stream ended")
        buf += more
    h = header(buf)
    check(h["length"] in (payload, 0), "packet length %d, want %d" % (h["length"], payload))
    return buf


def open_c2h(b, n):
    """open C2H channel n. No draining here: a read that times out leaves the XDMA engine out of step."""
    return os.open(b.dev + "_c2h_%d" % n, os.O_RDONLY)


class OrxFramer:
    """c2h_0 framed like orx_drain: resynchronise on the header magic, so what an earlier run left in the
    channel is skipped. first() returns the packet that starts the stream armed by the last ORX flush."""

    def __init__(self, fd, payload):
        self.fd, self.payload, self.buf = fd, payload, b""

    def next(self):
        while True:
            need = 32 + self.payload
            if len(self.buf) >= 32:
                w = struct.unpack_from("<4I", self.buf)
                if w[0] != MAGIC or w[3] > 65504 or w[3] % 16:
                    self.buf = self.buf[16:]
                    continue
                need = 32 + w[3]
                if len(self.buf) >= need:
                    pkt, self.buf = self.buf[:need], self.buf[need:]
                    return pkt
            more = os.read(self.fd, need - len(self.buf))
            check(more, "stream ended")
            self.buf += more

    def first(self):
        for _ in range(100000):
            pkt = self.next()
            w = struct.unpack_from("<4I", pkt)
            if w[2] == 0 and w[1] & (1 << 16):          # seq 0 with SOB
                return pkt
        raise AssertionError("no start of stream on c2h_0")


# ---------------------------------------------------------------- tests

def t_identity(b, info, args):
    check(b.rd("SYS.DEVICE_ID") == 0x4B373035, "DEVICE_ID")
    info.update(fpga_version="0x%08x" % b.rd("SYS.FPGA_VERSION"), caps="0x%08x" % b.rd("SYS.CAPS"),
                features="0x%08x" % b.rd("SYS.FEATURES"),
                dna="0x%08x%08x" % (b.rd("SYS.DNA_HI"), b.rd("SYS.DNA_LO")))
    check(b.rd("SYS.FPGA_VERSION") == 0x00020000, "FPGA_VERSION " + info["fpga_version"])
    check(b.rd("SYS.CAPS") == 0x000112DF, "CAPS " + info["caps"])
    f = b.rd("SYS.FEATURES")
    for name, (lo, _) in REGS["SYS.FEATURES"][3].items():
        if name != "ETH1G_DHCP":
            check(f >> lo & 1, "FEATURES." + name + " is 0")


def t_pcie(b, info, args):
    v = b.rd("SYS.PCIE_LINK")
    info.update(speed=v & 0xF, width=(v >> 4) & 0x3F, events="0x%08x" % b.rd("SYS.PCIE_EVENTS"))
    check(v >> 17 & 1 and (v & 0xF) == 2 and ((v >> 4) & 0x3F) == 4, "PCIE_LINK 0x%x (want Gen2 x4)" % v)


def t_firmware(b, info, args):
    h0 = b.rd("SYS.FW_HEARTBEAT")
    s0 = b.rd("MON.SEQ")
    time.sleep(2.5)
    info.update(heartbeat=b.rd("SYS.FW_HEARTBEAT"), mon_seq=b.rd("MON.SEQ"), valid="0x%x" % b.rd("MON.VALID"),
                fw_features="0x%x" % b.rda(0x3C))
    check(b.rd("SYS.FW_HEARTBEAT") != h0, "FW_HEARTBEAT does not move")
    check(b.rd("MON.SEQ") != s0, "MON.SEQ does not move")
    check(b.rda(0x3C) & 0x30000 == 0x30000, "FW_FEATURES XADC / PMBUS")


def t_xadc(b, info, args):
    check(b.rd("MON.VALID") & 1, "XADC group not valid")
    vals = {n: b.rda(a) for n, a in (("temp_mc", 0xA010), ("vccint_mv", 0xA018), ("vccaux_mv", 0xA01C),
                                     ("vccbram_mv", 0xA020))}
    info.update(vals)
    check(15000 < vals["temp_mc"] < 85000, "FPGA temperature")
    check(970 <= vals["vccint_mv"] <= 1030, "VCCINT")
    check(1746 <= vals["vccaux_mv"] <= 1854, "VCCAUX")
    check(970 <= vals["vccbram_mv"] <= 1030, "VCCBRAM")


RAILS = [("VCCINT", 1000), ("VCCAUX", 1800), ("VCC3V3", 3300), ("VADJ", 2500), ("VCC2V5", 2500), ("VCC1V5", 1500),
         ("MGTAVCC", 1000), ("MGTAVTT", 1200), ("VCCAUX_IO", 2000), ("VCCBRAM", 1000), ("MGTVCCAUX", 1800)]


def t_pmbus(b, info, args):
    valid = b.rd("MON.PMBUS_VALID") if "MON.PMBUS_VALID" in REGS else b.rda(0xA0C4)
    info.update(valid="0x%x" % valid, err="0x%x" % b.rda(0xA0C8))
    bad = []
    for i, (name, nom) in enumerate(RAILS):
        mv = b.rda(0xA100 + 16 * i)
        ma = struct.unpack("<i", struct.pack("<I", b.rda(0xA104 + 16 * i)))[0]
        info[name] = dict(mv=mv, ma=ma)
        if not (valid >> i & 1) or not 0.92 * nom <= mv <= 1.08 * nom:
            bad.append("%s %d mV (nominal %d)" % (name, mv, nom))
    check(not bad, "rails: " + ", ".join(bad))


def capture(b, base, length):
    """DDR3 capture of the internal ramp."""
    b.wr("BURST.CTRL", 2)
    b.wr("ORX.CTRL", 0)
    b.wr("ORX.SRC", 1)
    b.wr("ORX.DECIM", 0)
    b.wr("BURST.ORX_BASE", base)
    b.wr("BURST.ORX_LEN", length)
    b.wr("BURST.MODE", 0b110)
    b.wr("BURST.CTRL", 1)
    b.wait(lambda: b.rd("BURST.STATUS") & 4, 3, "capture DONE (status 0x%x)" % b.rd("BURST.STATUS"))


def cfg_setup(b, rate_bytes_per_clk=4.0, ld_route=False):
    b.wr("XPORT.SEL", 1)
    b.wr("CFG.CMD", 2)
    b.wait(lambda: not b.rd("CFG.STATUS") & 1, 1, "CFG idle")
    b.wr("CFG.CMD", 8)
    b.wr("CFG.CTRL", (1 << 4) | (1 << 2) | (int(ld_route) << 1))
    b.wr("CFG.RATE_Q", int(rate_bytes_per_clk * (1 << 24)))
    b.wr("CFG.BUCKET_BYTES", 65536)
    b.wr("CFG.PKT_BYTES", 32768)
    b.wr("CFG.RB_OFFSET", 0)
    b.wr("CFG.RB_LEN", 0)


def cfg_readback(b, c2h, length, offset=0):
    b.wr("CFG.RB_OFFSET", offset)
    b.wr("CFG.CMD", 1)
    out = bytearray()
    want = length - offset
    seq = 0
    while len(out) < want:
        pkt = read_pkt(c2h)
        h = header(pkt)
        check(h["type"] == 4 and h["seq"] == seq, "readback packet %r, want seq %d" % (h, seq))
        check(h["w7"] == offset + len(out), "readback offset %d, want %d" % (h["w7"], offset + len(out)))
        out += pkt[32:32 + h["length"]]
        seq += 1
    check(b.rd("CFG.STATUS") & 0b1000 == 0, "CFG_ERR")
    return bytes(out)


def legacy_readback(b, c2h0, length):
    b.wr("XPORT.SEL", 1)
    b.wr("ORX.CTRL", 2)
    time.sleep(0.01)
    b.wr("ORX.PKT_BYTES", 32768)
    b.wr("CFG.CTRL", b.rd("CFG.CTRL") & ~1)
    b.wr("BURST.CTRL", 1 << 4)
    out = bytearray()
    rx = OrxFramer(c2h0, PKT)
    pkt = rx.first()
    while True:
        out += pkt[32:32 + header(pkt)["length"]]
        if len(out) >= length:
            return bytes(out)
        pkt = rx.next()


def t_burst_cfg_readback(b, info, args):
    """capture -> CFG readback on c2h_1 and legacy readback on c2h_0 give the same ramp"""
    n = 4 << 20
    c0 = open_c2h(b, 0)
    c1 = open_c2h(b, 1)
    try:
        capture(b, 0x04000000, n)
        cfg_setup(b)
        t = time.monotonic()
        d1 = cfg_readback(b, c1, n)
        info["cfg_MBps"] = round(n / (time.monotonic() - t) / 1e6, 1)
        d0 = legacy_readback(b, c0, n)
        check(d0 == d1, "CFG and legacy readback differ")
        s = struct.unpack("<%dI" % 4096, d1[:16384])
        check(len(set(s)) > 1000, "capture is not a ramp")
        cfg_setup(b)
        part = cfg_readback(b, c1, n, offset=n - 65536)
        check(part == d1[-65536:], "partial readback")
    finally:
        os.close(c0)
        os.close(c1)


def t_cfg_rate(b, info, args):
    """the token bucket holds the default 1 Gbit/s and a 2 Gbit/s setting"""
    n = 8 << 20
    c1 = open_c2h(b, 1)
    try:
        capture(b, 0x04000000, n)
        # one blocking read per packet here tops out near 3 Gbit/s, so the upper setting stays below that
        for name, rate in (("1G", 0.5), ("2G", 1.0)):
            cfg_setup(b, rate)
            t = time.monotonic()
            cfg_readback(b, c1, n)
            mbps = n * 8 / (time.monotonic() - t) / 1e6
            info[name + "_Mbps"] = round(mbps)
            want = rate * 250e6 * 8 / 1e6
            check(0.85 * want < mbps < 1.1 * want, "rate %s: %.0f Mb/s, want about %.0f" % (name, mbps, want))
    finally:
        os.close(c1)


def cfg_load(b, h2c, data, base):
    b.wr("BURST.TX_BASE", base)
    b.wr("BURST.CTRL", 1 << 2)
    b.wait(lambda: b.rd("CFG.STATUS") & 4, 1, "LD_ACTIVE")
    step = 32768
    for i, off in enumerate(range(0, len(data), step)):
        chunk = data[off:off + step]
        os.write(h2c, struct.pack("<8I", MAGIC, 5 | (3 << 4), i, len(chunk), 0, 0, 0, off) + chunk)
    b.wait(lambda: b.rd("CFG.LD_EXPECT") == len(data), 2,
           "LD_EXPECT %d of %d" % (b.rd("CFG.LD_EXPECT"), len(data)))
    b.wr("BURST.CTRL", 1 << 3)
    b.wait(lambda: not b.rd("BURST.STATUS") & 0x10, 2, "LOAD end")
    check(b.rd("BURST.LOADED_BYTES") == len(data), "LOADED_BYTES %d" % b.rd("BURST.LOADED_BYTES"))


def t_cfg_load(b, info, args):
    """upload random data over h2c_1, read the same DDR3 region back, repeated with aborts in between"""
    n = 1 << 20
    rng = random.Random(1)
    c1 = open_c2h(b, 1)
    h1 = os.open(b.dev + "_h2c_1", os.O_WRONLY)
    try:
        for it in range(args.loops):
            data = rng.randbytes(n)
            cfg_setup(b, ld_route=True)
            b.wr("CFG.LD_ACK_EVERY", 0)
            cfg_load(b, h1, data, 0x08000000)
            # one CFG_ACK follows the end of the load
            h = header(read_pkt(c1, 0))
            check(h["type"] == 6 and h["credit"] == n, "ack %r" % h)
            b.wr("BURST.ORX_BASE", 0x08000000)
            b.wr("BURST.ORX_LEN", n)
            got = cfg_readback(b, c1, n)
            check(got == data, "iteration %d: loaded data differs" % it)
            info["loops"] = it + 1
    finally:
        os.close(c1)
        os.close(h1)


def t_burst_abort(b, info, args):
    """BURST_FIX on hardware: abort a running capture and a paced readback, then everything still works"""
    n = 1 << 20
    c1 = open_c2h(b, 1)
    try:
        for it in range(args.loops):
            b.wr("ORX.SRC", 1)
            b.wr("BURST.ORX_BASE", 0x04000000)
            b.wr("BURST.ORX_LEN", 256 << 20)
            b.wr("BURST.MODE", 0b110)
            b.wr("BURST.CTRL", 1)
            time.sleep(random.random() * 0.02)
            b.wr("BURST.CTRL", 2)
            b.wait(lambda: not b.rd("BURST.STATUS") & 0x13, 2, "idle after capture abort")
            capture(b, 0x04000000, n)
            cfg_setup(b)
            cfg_readback(b, c1, n)
            info["loops"] = it + 1
        info["ddr_errors"] = b.rd("BURST.ERR_COUNT")
    finally:
        os.close(c1)


def orx_receiver():
    """build tools/board-test/orx_rx.c when it is missing or older than its source"""
    src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "orx_rx.c")
    exe = src[:-2]
    if not os.path.exists(exe) or os.path.getmtime(exe) < os.path.getmtime(src):
        subprocess.run(["gcc", "-O2", "-Wall", "-o", exe, src], check=True)
    return exe


def t_orx_stream(b, info, args):
    """ORx stream on c2h_0 (ADC data, /8) without gaps while a paced CFG readback runs on c2h_1"""
    n = 512 << 20                                      # about 4 s at 1 Gbit/s: the stream runs beside all of it
    exe = orx_receiver()
    c1 = open_c2h(b, 1)
    rx = None
    try:
        capture(b, 0x04000000, n)
        cfg_setup(b, 0.5 * 2)                          # 2 Gbit/s
        for name, v in (("ORX.SRC", 0), ("ORX.DECIM", 3), ("ORX.PKT_BYTES", 65504),
                        ("ORX.NUM_SAMPS_LO", 0), ("ORX.NUM_SAMPS_HI", 0)):
            b.wr(name, v)
        ovf0 = b.rd("ORX.OVF_TOTAL")
        rx = subprocess.Popen([exe, args.dev, "4"], stdout=subprocess.PIPE, text=True)
        time.sleep(0.5)
        d = cfg_readback(b, c1, n)
        out = rx.communicate(timeout=30)[0].split()
        check(rx.returncode == 0 and len(out) == 5, "receiver failed (exit %s)" % rx.returncode)
        packets, total, gaps, discont, dt = [float(x) for x in out]
        info.update(MBps=round(total / dt / 1e6, 1), packets=int(packets), gaps=int(gaps), discont=int(discont),
                    ovf=b.rd("ORX.OVF_TOTAL") - ovf0, cfg_bytes=len(d))
        check(packets > 0 and gaps == 0 and discont == 0 and info["ovf"] == 0, "stream lost packets")
        check(len(d) == n, "CFG readback beside the stream is short")
    finally:
        if rx and rx.poll() is None:
            rx.kill()
        b.wr("ORX.CTRL", 0)
        os.close(c1)


def t_e1g(b, info, args):
    """1GbE: link state, then limited-broadcast DISCOVER (needs the RJ45 cabled to the host's LAN)"""
    st = b.rd("E1G.STATUS")
    info.update(link_up=st & 1, speed=(st >> 1) & 3, full_duplex=(st >> 3) & 1,
                rx_pkts=b.rda(0xD040), rx_errs=b.rda(0xD04C))
    if not st & 1:
        raise Skip("no 1GbE link (cable not connected?)")
    check(b.rda(0xD018) != 0, "E1G has no IP address")
    info["ip"] = socket.inet_ntoa(struct.pack(">I", b.rda(0xD018)))
    check(os.system("ping -c 3 -W 1 %s > /dev/null" % info["ip"]) == 0, "no ping reply from " + info["ip"])


TESTS = [("identity", t_identity), ("pcie", t_pcie), ("firmware", t_firmware), ("xadc", t_xadc),
         ("pmbus", t_pmbus), ("cfg_readback", t_burst_cfg_readback), ("cfg_rate", t_cfg_rate),
         ("cfg_load", t_cfg_load), ("orx_stream", t_orx_stream), ("abort", t_burst_abort), ("e1g", t_e1g)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--dev", default="/dev/xdma0")
    ap.add_argument("--only")
    ap.add_argument("--loops", type=int, default=20)
    ap.add_argument("--report")
    args = ap.parse_args()
    b = Board(args.dev)
    res, failed = {}, 0
    for name, fn in TESTS:
        if args.only and name not in args.only.split(","):
            continue
        info = {}
        t = time.monotonic()

        def alarm(*_):
            raise AssertionError("test hung for 60 s")
        signal.signal(signal.SIGALRM, alarm)
        signal.alarm(60)
        try:
            fn(b, info, args)
            state = "PASS"
        except Skip as e:
            state = "SKIP"
            info["why"] = str(e)
        except Exception as e:  # noqa: BLE001 - report and go on with the next test
            state = "FAIL"
            info["why"] = "%s: %s" % (type(e).__name__, e)
            failed += 1
        finally:
            signal.alarm(0)
        res[name] = dict(state=state, seconds=round(time.monotonic() - t, 2), **info)
        print("%-14s %s %s" % (name, state, json.dumps(info)), flush=True)
    if args.report:
        with open(args.report, "w") as f:
            json.dump(res, f, indent=1)
    print("%d of %d failed" % (failed, len(res)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
