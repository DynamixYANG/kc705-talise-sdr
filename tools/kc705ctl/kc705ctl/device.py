# SPDX-License-Identifier: MIT
"""Device handle: transport + RPC + register map helpers + burst data path."""
import math
import struct
import time

from . import regmap
from .rpc import RpcClient
from .transport import (FLAG_EOB, FLAG_SOB, FLAG_HAS_TIME, PKT_HDR, PKT_ORX, PKT_TX, PcieTransport, TransportError,
                        UdpTransport, pack_header, unpack_header)

R = regmap.REGS


def reg_addr(name_or_addr):
    if isinstance(name_or_addr, int):
        return name_or_addr
    key = name_or_addr.upper()
    if key in R:
        return R[key][0]
    try:
        return int(name_or_addr, 0)
    except ValueError:
        raise KeyError(f"unknown register {name_or_addr}") from None


def decode_fields(name, value):
    fields = R[name][3] if name in R else {}
    return {f: (value >> lo) & ((1 << w) - 1) for f, (lo, w) in fields.items()}


class Device:
    def __init__(self, transport):
        self.t = transport
        dev_id = self.t.read32(R["SYS.DEVICE_ID"][0])
        if dev_id != regmap.CONST["DEVICE_ID"]:
            raise TransportError(f"not a KC705 SDR image (DEVICE_ID 0x{dev_id:08x})")
        proto = self.t.read32(R["SYS.PROTO_VERSION"][0])
        if proto >> 16 != regmap.PROTO_VERSION >> 16:
            raise TransportError(f"FPGA protocol {proto >> 16}.{proto & 0xFFFF}, tool needs {regmap.PROTO_VERSION >> 16}.x")
        self.rpc = RpcClient(self.t)

    @classmethod
    def open(cls, addr=None, pcie=None, ctrl_port=None, data_port=None):
        if pcie:
            return cls(PcieTransport(pcie))
        return cls(UdpTransport(addr or "192.168.10.2", ctrl_port, data_port))

    def read(self, reg):
        return self.t.read32(reg_addr(reg))

    def write(self, reg, value):
        self.t.write32(reg_addr(reg), value)

    def info(self):
        g = lambda n: self.read(n)
        v = g("SYS.FPGA_VERSION")
        p = g("SYS.PROTO_VERSION")
        caps = g("SYS.CAPS")
        return {
            "transport": repr(self.t),
            "fpga_version": f"{v >> 24}.{(v >> 16) & 0xFF}.{v & 0xFFFF}",
            "git_hash": f"{g('SYS.GIT_HASH'):08x}",
            "build_time": time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(g("SYS.BUILD_TIME"))),
            "protocol": f"{p >> 16}.{p & 0xFFFF}",
            "serial": f"{g('SYS.DNA_LO') | (g('SYS.DNA_HI') << 32):014x}",
            "caps": ", ".join(k.lower() for k, val in decode_fields("SYS.CAPS", caps).items() if val and k not in ("NUM_TX", "NUM_ORX"))
            + f"; {decode_fields('SYS.CAPS', caps)['NUM_TX']} Tx, {decode_fields('SYS.CAPS', caps)['NUM_ORX']} ORx",
            "sample_rate": g("SYS.SAMPLE_RATE"),
            "transport_sel": ["none", "pcie", "sfp", "?"][g("XPORT.SEL") & 3],
        }

    def claim(self):
        """Select this transport for the data path (refused by the FPGA while streams run)."""
        st = decode_fields("XPORT.STATUS", self.read("XPORT.STATUS"))
        if st["BUSY"] and st["ACTIVE"] != self.t.transport_id:
            raise TransportError("data path busy on the other transport")
        self.write("XPORT.SEL", self.t.transport_id)

    # ---- burst data path -------------------------------------------------------------------------------
    def burst_load(self, payload, chan_mask, fmt=0):
        """payload: wire-format bytes, channel-interleaved (docs/protocol.md)."""
        align = 48 if fmt == 1 else 16
        unit = 192 if fmt == 1 else 64  # DDR3 burst lengths are multiples of 64 bytes
        if len(payload) % unit:
            payload += b"\0" * (unit - len(payload) % unit)
        self.claim()
        self.write("TX.CHAN_MASK", chan_mask)
        self.write("TX.FORMAT", fmt)
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["LOAD"][0])
        link = self.t.open_tx()
        try:
            self.write("TX.CTRL", 1)
            step = min(getattr(link, "max_payload", 8160), 8160) // align * align
            seq = -1
            for seq, off in enumerate(range(0, len(payload), step)):
                chunk = payload[off : off + step]
                link.send(pack_header(PKT_TX, chan_mask, fmt, 0, seq, len(chunk)) + chunk, seq)
            # control and data travel separately: wait until the last packet has been accepted
            deadline = time.monotonic() + 2.0
            while self.read("TX.LAST_SEQ") != seq:
                if time.monotonic() > deadline:
                    raise TransportError("burst load: FPGA did not receive all packets")
                time.sleep(0.001)
        finally:
            link.close()
            self.write("TX.CTRL", 0)
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["LOAD_DONE"][0])
        loaded = self.read("BURST.LOADED_BYTES")
        if loaded < len(payload):
            raise TransportError(f"FPGA stored {loaded} of {len(payload)} bytes")
        self.write("BURST.TX_BASE", 0)
        self.write("BURST.TX_LEN", len(payload))
        return len(payload)

    def num_orx(self):
        """ORx streams of the FPGA image (SYS.CAPS.NUM_ORX); 1 on the ADRV9008-2, which has one ORx path."""
        return max(1, decode_fields("SYS.CAPS", self.read("SYS.CAPS"))["NUM_ORX"])

    def burst_arm(self, trig=None, repeat=1, capture_samples=0, capture_mask=3, capture_fmt=0, play=True):
        f = R["BURST.MODE"][3]
        capture_mask &= (1 << self.num_orx()) - 1
        capture_mask = capture_mask or 1
        mode = (play << f["PLAY"][0]) | ((capture_samples > 0) << f["CAPTURE"][0]) | ((trig is None) << f["IMMEDIATE"][0])
        if capture_samples:
            nch = bin(capture_mask).count("1")
            per = 3 * nch if capture_fmt == 1 else 4 * nch
            q = 192 if capture_fmt == 1 else 64  # multiple of 64 bytes and of the sc12 group
            nbytes = (capture_samples * per + q - 1) // q * q
            ddr = self.read("BURST.DDR_SIZE")
            self.write("ORX.CHAN_MASK", capture_mask)
            self.write("ORX.FORMAT", capture_fmt)
            self.write("BURST.ORX_BASE", ddr // 2)
            self.write("BURST.ORX_LEN", nbytes)
        self.write("BURST.TX_REPEAT", repeat)
        self.t.write64(R["BURST.TRIG_TIME_LO"][0], trig or 0)
        self.write("BURST.MODE", mode)
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["ARM"][0])

    def has_rx_lane(self):
        """SYS.FEATURES.BURST_RX_LANE: second DDR3 lane that captures ORx while the Tx lane plays (T7)."""
        return bool(decode_fields("SYS.FEATURES", self.read("SYS.FEATURES")).get("BURST_RX_LANE"))

    def burst_arm_rx(self, samples, trig=None, capture_mask=1, capture_fmt=0):
        """Capture-only job on the RX lane (ARM_RX): uses ORX_BASE / ORX_LEN / TRIG_TIME and MODE.IMMEDIATE; the Tx lane
        may be playing."""
        if not self.has_rx_lane():
            raise TransportError("FPGA image has no RX lane (SYS.FEATURES.BURST_RX_LANE = 0)")
        capture_mask &= (1 << self.num_orx()) - 1
        capture_mask = capture_mask or 1
        nch = bin(capture_mask).count("1")
        per = 3 * nch if capture_fmt == 1 else 4 * nch
        q = 192 if capture_fmt == 1 else 64
        nbytes = (samples * per + q - 1) // q * q
        ddr = self.read("BURST.DDR_SIZE")
        self.write("ORX.CHAN_MASK", capture_mask)
        self.write("ORX.FORMAT", capture_fmt)
        self.write("BURST.ORX_BASE", ddr // 2)
        self.write("BURST.ORX_LEN", nbytes)
        self.t.write64(R["BURST.TRIG_TIME_LO"][0], trig or 0)
        self.write("BURST.MODE", (trig is None) << R["BURST.MODE"][3]["IMMEDIATE"][0])
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["ARM_RX"][0])

    def burst_wait_rx(self, timeout=10.0):
        deadline = time.monotonic() + timeout
        while True:
            st = decode_fields("BURST.STATUS_RX", self.read("BURST.STATUS_RX"))
            if st["ERROR"]:
                raise TransportError("RX lane capture overrun (BURST.ERR_COUNT_RX)")
            if st["DONE"]:
                return st
            if time.monotonic() > deadline:
                raise TransportError("RX lane capture not done")
            time.sleep(0.001)

    def burst_abort_rx(self):
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["ABORT_RX"][0])

    def burst_wait(self, timeout=10.0):
        deadline = time.monotonic() + timeout
        while True:
            st = decode_fields("BURST.STATUS", self.read("BURST.STATUS"))
            if st["ERROR"]:
                raise TransportError("burst engine error")
            if st["DONE"]:
                return st
            if time.monotonic() > deadline:
                raise TransportError("burst not done")
            time.sleep(0.001)

    def burst_readback(self, timeout=5.0, rx=False):
        """Returns (first_timestamp, chan_mask, fmt, payload bytes) of the ORx capture. rx: the capture came from
        burst_arm_rx, read it back through the RX lane (READBACK_RX), a Tx playback goes on."""
        self.claim()
        # stop any ORx stream and empty the ORx / C2H path: the readback only starts with ORX.CTRL.ENABLE low,
        # and packets of a stream that was stopped unread must not come out in front of it
        self.write("ORX.CTRL", 2)
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["READBACK_RX" if rx else "READBACK"][0])
        link = self.t.open_rx(8192)
        data, first, mask, fmt = bytearray(), None, 0, 0
        try:
            self.write("ORX.CTRL", 1)
            deadline = time.monotonic() + timeout
            while True:
                pkt = link.recv(0.2)
                if pkt is None:
                    if time.monotonic() > deadline:
                        raise TransportError("burst readback timed out")
                    continue
                try:
                    h = unpack_header(pkt)
                except TransportError:
                    continue                       # truncated leftover of an earlier stream
                if h["type"] != PKT_ORX or len(pkt) < PKT_HDR + h["length"]:
                    continue
                if first is None and not h["flags"] & FLAG_SOB:
                    continue                       # leftover of an earlier stream: the readback starts with SOB
                if first is None:
                    first, mask, fmt = h["timestamp"], h["chan_mask"], h["format"]
                data += pkt[PKT_HDR : PKT_HDR + h["length"]]
                if h["flags"] & FLAG_EOB:
                    break
        finally:
            self.write("ORX.CTRL", 2)  # flush / stop
            link.close()
        return first, mask, fmt, bytes(data)

    # ---- BIST / debug (SYS.CAPS.DBG) ------------------------------------------------------------------------
    DBG_TAPS = {"orx_jesd": 0, "orx_src": 1, "orx_host": 2, "tx_jesd": 3, "tx_host": 4, "tx_lb_src": 5, "ramp": 6}
    PM_NAMES = ["orx_jesd", "orx_host", "tx1_jesd", "tx2_jesd", "tx_host"]
    PM_NAMES_SCAN = ["orx_jesd", "rx1_jesd", "tx1_jesd", "tx2_jesd", "rx2_jesd"]  # T27 images: JESD ports only

    def has_dbg(self):
        return bool(decode_fields("SYS.CAPS", self.read("SYS.CAPS")).get("DBG"))

    def _need_dbg(self):
        if not self.has_dbg():
            raise TransportError("FPGA image has no DBG block (SYS.CAPS.DBG = 0)")

    def dbg_capture(self, tap_a, nsamp, tap_b=None, tx_ch=0, timeout=5.0):
        """DDR3 capture of a DBG tap (or two device-rate taps). Returns dict with t0, rate_log2, chan_mask and
        'slots': list of per-slot lists of complex samples (I + jQ, int scale)."""
        self._need_dbg()
        ta = self.DBG_TAPS[tap_a] if isinstance(tap_a, str) else int(tap_a)
        tb = None if tap_b is None else (self.DBG_TAPS[tap_b] if isinstance(tap_b, str) else int(tap_b))
        ctrl = 1 | ((tb is not None) << 1) | ((tx_ch & 1) << 2) | (ta << 8) | ((tb or 0) << 12)
        self.write("DBG.CAP_CTRL", ctrl)
        st = decode_fields("DBG.CAP_STATUS", self.read("DBG.CAP_STATUS"))
        if st["CFG_ERR"]:
            self.write("DBG.CAP_CTRL", 0)
            raise ValueError("DUAL needs two device-rate taps (orx_jesd, orx_src, tx_jesd, ramp; tx_lb_src unless "
                             "loopback B)")
        nch = 2 if st["CHAN_MASK"] == 3 else 1
        nbytes = (nsamp * 4 * nch + 63) // 64 * 64
        ddr = self.read("BURST.DDR_SIZE")
        try:
            self.write("BURST.ORX_BASE", ddr // 2)
            self.write("BURST.ORX_LEN", nbytes)
            f = R["BURST.MODE"][3]
            self.write("BURST.MODE", (1 << f["CAPTURE"][0]) | (1 << f["IMMEDIATE"][0]))
            self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["ARM"][0])
            self.burst_wait(timeout)
            first, mask, _fmt, data = self.burst_readback(timeout)
        finally:
            self.write("DBG.CAP_CTRL", 0)
        n = len(data) // 4
        v = struct.unpack(f"<{2 * n}h", data[: 4 * n])
        iq = [complex(v[2 * k], v[2 * k + 1]) for k in range(n)]
        slots = [iq[0::2], iq[1::2]] if mask == 3 else [iq]
        return {"t0": first, "chan_mask": mask, "rate_log2": st["RATE_LOG2"], "slots": slots,
                "cap_lat": self.read("DBG.CAP_LAT")}

    def dbg_meters(self, log2n=None, clip=None, run=True):
        """Power meters: per meter pwr (mean I^2+Q^2), dBFS (full-scale sine = 0 dBFS), peak, clips, DC, seq."""
        self._need_dbg()
        if log2n is not None or not run:
            cur = self.read("DBG.PM_CTRL")
            self.write("DBG.PM_CTRL", (log2n if log2n is not None else cur & 0x1F) | (0x100 if run else 0))
        if clip is not None:
            self.write("DBG.PM_CLIP", clip)
        a0, count, stride, _ = regmap.ARRAYS["DBG.PM_PWR_LO"]
        s32 = lambda x: x - (1 << 32) if x & 0x80000000 else x
        out = {}
        # SYS.FEATURES bit 14 (T27 time-shared meters): meters 1 and 4 are Rx1 / Rx2 JESD (tied off, no window yet)
        names = self.PM_NAMES_SCAN if self.read("SYS.FEATURES") >> 14 & 1 else self.PM_NAMES
        for m, name in enumerate(names[:count]):
            a = a0 + stride * m
            lo = self.read(a)                       # latches the rest of the set
            w = [self.read(a + 4 * k) for k in range(1, 7)]
            pwr = lo | (w[0] << 32)
            out[name] = {"pwr": pwr, "dbfs": round(10 * math.log10(pwr / 2 ** 30), 2) if pwr else None,
                         "peak": w[1], "clips": w[2], "dc_i": s32(w[3]), "dc_q": s32(w[4]), "seq": w[5]}
        ctrl = self.read("DBG.PM_CTRL")
        out["window_log2"] = ctrl & 0x1F
        out["run"] = bool(ctrl & 0x100)
        return out

    def dbg_gpmon(self, clear=False):
        self._need_dbg()
        e0, ne, se, _ = regmap.ARRAYS["DBG.GPMON_EDGES"]
        h0, nh, sh, _ = regmap.ARRAYS["DBG.GPMON_HIGH"]
        log2n = self.read("DBG.PM_CTRL") & 0x1F
        r = {"window_clocks": 1 << log2n, "level": self.read("DBG.GPMON_LEVEL"),
             "sticky": self.read("DBG.GPMON_STICKY"),
             "edges": [self.read(e0 + se * n) for n in range(ne)],
             "high": [self.read(h0 + sh * n) for n in range(nh)]}
        if clear:
            self.write("DBG.GPMON_STICKY", 0)
        return r

    LB_SRC = {"off": 0, "dev": 1, "host": 2, "zero": 3}

    def dbg_loopback(self, src, gain=1.0, tx_map=1, timeout_s=10, delay=0):
        """src: off | dev (A: ORx JESD -> Tx DAC) | host (B: ORx decim -> Tx interp) | zero. gain: linear, [-1, 1).
        delay: mode A extra delay in device clocks (0-255)."""
        self._need_dbg()
        code = self.LB_SRC[src]
        self.write("DBG.LB_CTRL", 0)
        if code == 0:
            return self.dbg_lb_status()
        g = max(-32768, min(32767, int(round(gain * 32768))))
        self.write("DBG.LB_GAIN", g & 0xFFFF)
        self.write("DBG.LB_TIMEOUT", timeout_s)
        self.write("DBG.LB_DELAY", delay & 0xFF)
        self.write("DBG.LB_CTRL", code | ((tx_map & 3) << 4) | (1 << 8))
        return self.dbg_lb_status()

    def dbg_lb_status(self):
        st = decode_fields("DBG.LB_STATUS", self.read("DBG.LB_STATUS"))
        c = self.read("DBG.LB_CTRL")
        return {"tx_src": [k for k, v in self.LB_SRC.items() if v == c & 3][0], "armed": bool(c >> 8 & 1),
                "active": bool(st["ACTIVE"]), "expired": bool(st["EXPIRED"]), "underrun": bool(st["UNDERRUN"]),
                "delay_clk": self.read("DBG.LB_DELAY"), "latency_ticks": self.read("DBG.LB_LAT")}

    MON_VALID = ["xadc", "ad_temp", "auxadc", "gain_atten", "pll_lo", "tx_power", "jesd", "pmbus", "ad9528"]

    def mon(self):
        """MON telemetry mirror (contract §1.5, written by kc705-cfgd). Groups whose VALID bit is 0 are None."""
        if not self.has_dbg():
            raise TransportError("FPGA image has no MON block (SYS.CAPS.DBG = 0)")
        s32 = lambda x: x - (1 << 32) if x & 0x80000000 else x
        g = self.read
        arr = lambda name, k: g(regmap.ARRAYS["MON." + name][0] + regmap.ARRAYS["MON." + name][2] * k)
        valid = g("MON.VALID")
        v = {n: bool(valid >> b & 1) for b, n in enumerate(self.MON_VALID)}
        feats = g("SYS.FEATURES")
        out = {"feature_mon": bool(feats >> 6 & 1), "seq": g("MON.SEQ"), "valid": {k: x for k, x in v.items()},
               "period_ms": g("MON.PERIOD_MS")}
        if v["xadc"]:
            out["xadc"] = {"fpga_temp_c": s32(g("MON.FPGA_TEMP_MC")) / 1000,
                           "fpga_temp_max_c": s32(g("MON.FPGA_TEMP_MAX_MC")) / 1000,
                           "vccint_mv": g("MON.VCCINT_MV"), "vccaux_mv": g("MON.VCCAUX_MV"),
                           "vccbram_mv": g("MON.VCCBRAM_MV"), "vp_mv": g("MON.XADC_VP_MV"),
                           "vaux_mv": [arr("XADC_VAUX_MV", k) for k in range(2)]}
        if v["ad_temp"]:
            out["ad_temp_c"] = s32(g("MON.AD_TEMP_MC")) / 1000
        if v["auxadc"]:
            out["auxadc_mv"] = [arr("AD_AUXADC", k) & 0xFFFF for k in range(4)]
        if v["gain_atten"]:
            og = g("MON.ORX_GAIN")
            out["tx_atten_db"] = [arr("TX_ATTEN_MDB", k) / 1000 for k in range(2)]
            out["orx_gain"] = {"index": og & 0xFF, "input": (og >> 8 & 1) + 1,
                               "gain_db": ((og >> 16) - (0x10000 if og & 0x80000000 else 0)) / 1000}
            out["orx_in_dbm"] = s32(g("MON.ORX_IN_MDBM")) / 1000
        if v["pll_lo"]:
            out["pll_lock"] = f"0x{g('MON.PLL_LOCK'):02x}"
            out["rf_lo_hz"] = g("MON.RF_LO_HZ_LO") | g("MON.RF_LO_HZ_HI") << 32
            out["aux_lo_hz"] = g("MON.AUX_LO_HZ_LO") | g("MON.AUX_LO_HZ_HI") << 32
            out["lo_settled"] = g("MON.LO_SETTLED_TS_LO") | g("MON.LO_SETTLED_TS_HI") << 32
        if v["tx_power"]:
            out["tx_pwr_raw"] = [arr("TX_PWR", k) for k in range(2)]
        if v["jesd"]:
            out["radio_state"] = g("MON.RADIO_STATE")
            out["track_cals"] = f"0x{g('MON.TRACK_CALS'):08x}"
            out["jesd"] = f"0x{g('MON.JESD'):06x}"
            out["pa_prot_flags"] = f"0x{g('MON.PA_PROT_FLAGS'):x}"
        if v["ad9528"]:
            out["ad9528"] = {"stat": f"0x{g('MON.AD9528_STAT'):06x}", "poll_ms": g("MON.AD9528_POLL_MS"),
                             "err": g("MON.AD9528_ERR")}
        if v["pmbus"]:
            pv = g("MON.PMBUS_VALID")
            out["pmbus"] = {"seq": g("MON.PMBUS_SEQ"), "err": f"0x{g('MON.PMBUS_ERR'):08x}", "rails": [
                {"rail": r, "vout_mv": arr("RAIL_VOUT_MV", r), "iout_ma": s32(arr("RAIL_IOUT_MA", r)),
                 "temp_c": s32(arr("RAIL_TEMP_MC", r)) / 1000, "status": f"0x{arr('RAIL_STATUS', r):08x}"}
                for r in range(12) if pv >> r & 1]}
        return out
