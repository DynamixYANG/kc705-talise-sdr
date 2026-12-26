# 2026-12-15 SoapySDR driver bring-up, GNU Radio blocks, gqrx

Branch (development branch, not published here) (from (development branch, not published here) 87d062f). Host software only; no RTL/FW change, no flash write,
no host PC reboot.

## Changes
- libkc705: ORx restart when the SOB packet is lost (record 2026-12-15-soapy-orx-sob-restart.md).
- libkc705: `TxStream::stop` closes the Tx link before disabling the Tx engine (process hung in io_destroy otherwise).
- `gnuradio/`: `gr_kc705` package, two GRC blocks, `kc705_tx_rx.grc`, `kc705_loopback_headless.py`, gqrx config.
- `examples/python/`: `kc705_txrx_test.py`, `kc705_burst_cw.py`. `scripts/install-soapy-module.sh`.
- `docs/soapy-gnuradio-gqrx.md`: how to build, install, use, and the measured results.

## Expected / observed
Expected: Soapy source/sink usable from GNU Radio and gqrx on the real board. Observed: all three work at 61.44 MSPS
(see the doc). The installed system module in /usr/local was NOT replaced (the author could not type the sudo password);
tests used a renamed copy (`driver=kc7x5`) through SOAPY_SDR_PLUGIN_PATH. The tagged release carries the built module.
Open: install it system-wide; Tx+ORx simultaneously at 61.44 MSPS reports ORx overflows from time to time.
