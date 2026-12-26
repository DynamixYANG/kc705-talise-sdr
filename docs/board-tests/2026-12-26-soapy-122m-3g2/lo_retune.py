#!/usr/bin/env python3
"""LO_RETUNE (0x0023) of the RF PLL with forced calibration (flags=1), no stream running. usage: lo_retune.py <freq_hz>
Prints: LO readback and lock before, the RPC job result, LO readback / lock / calibration status after."""
import sys, os, json
sys.path.insert(0, os.path.expanduser("~/work/ofdm-gr/tools/kc705ctl"))
from kc705ctl import cli
from kc705ctl.device import Device
hz = int(float(sys.argv[1]))
a = cli.build_parser().parse_args(["--pcie", "/dev/xdma0", "status"])
dev = Device.open(a.addr, a.pcie, a.ctrl_port, a.data_port)
def state(tag):
    _, w = dev.rpc.call("GET_LO", [0]); _, lk = dev.rpc.call("LO_LOCKED")
    _, cs = dev.rpc.call("CAL_STATUS")
    print(tag, json.dumps({"lo_hz": w[0] | (w[1] << 32), "locked": bool(lk[0] & 1),
          "init_cals_done": "0x%08x" % cs[0], "init_cal_errors": "0x%08x" % cs[1],
          "done_names": cli.mask_names(cs[0], cli.INIT_CALS)}), flush=True)
state("before:")
r = dev.rpc.job("LO_RETUNE", [0, hz & 0xFFFFFFFF, hz >> 32, 1], timeout=120)
print("LO_RETUNE job id/result:", r, flush=True)
state("after: ")
