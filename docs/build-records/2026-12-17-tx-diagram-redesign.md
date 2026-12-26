# 2026-12-17 Tx page diagram redesign (GUI only)

Change: `host/talise-config/gui/pages/TxPage.cpp` only. No RTL, no firmware, no board writes.
- Two bands: FPGA on top, Talise below, one lane per channel.
- Source per channel: External / DDR3 dropdown (gated RTL: both channels still share one path), digital output switch per channel.
- TX.INTERP stays one shared block (per-channel interpolation needs RTL, see RTL backlog below).
- Talise interpolation block shows PFIR, THB1, THB2, INT5 from PROFILE_DETAIL.
- DAC node with DAC symbol, LO links to both mixers, DSA shows the actual attenuation (was "rb"), attenuation entry moves to Advanced.
- Multi-option items are dropdowns. Text shortened; one capitalization style (sentence case) and one font.

RTL backlog (not implemented, no synthesis):
1. Per-channel Source select (External / DDR3): `dp_core.v` selects `dac_src` for the whole word.
2. Per-channel TX.INTERP: one shared interpolator and register today.

Expected: ctest still passes; mock screenshots of the Tx page show the new diagram.
