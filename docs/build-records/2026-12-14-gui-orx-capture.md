# GUI / host change: ORx Capture on the M2b bitstream (2026-12-14)

Board: 66c99bc bit, FW 08945ea (flash). Request: ORx Capture fully working and tested, including the GUI display.

## Found before the change (by reading the code)
* DDR3 readback goes through the ORx stream channel (c2h_0) and `RxStream::start`, which also sets
  ORX.CTRL.ENABLE, so live ORx samples can enter the readback; it also collides with the waterfall / Soapy.
* The Source box writes ORX.SRC only when the user changes it, so the capture may use another source than shown.
* No way to press Single Shot on the real board from a script, so the page was never exercised there.

## Changes before this compile
1. Merge (development branch, not published here) (regmap with the CFG block, host sim, board test).
2. libkc705: DDR3 readback over the config channel (c2h_1, CFG block, 1 Gbit/s pacer, one packet per read)
   when SYS.FEATURES has CFG_CHAN and CFG_PCIE; the old path stays for other transports and images.
3. ORx Capture page: write ORX.SRC before each capture; refuse while the ORx stream engine is running and the
   source would have to change.
4. `talise-config --capture-shots DIR`: connect only (no INIT), press Single Shot for each source, save PNGs
   and print the result line.
Firmware: rebuilt from (development branch, not published here) 08945ea without source changes (same image as in flash is expected).

## Expected
ctest passes; on the board every source captures 65536 samples without an error, the ramp source shows a ramp,
and the page draws a spectrum and waterfall.

## Results

* Firmware rebuild from (development branch, not published here) e17fd49: byte-identical to the image in flash (ELF md5
  586d9414f49bf09d03decc12c49ee5fc), so nothing was reflashed.
* GUI build and ctest: 88/88 (one mock test updated: the merged firmware RPC server now answers CAPS_GET).

Second change before the next compile: reset the spectrum average and max hold when the source or rate changes
(on the board the ramp spectrum still showed the previous ORx signal), and add `tcfg-capture-check` (ramp
capture through libkc705 at several lengths). Expected: ramp spectrum without the ORx features, all lengths PASS.

## Board result (2026-12-14, host PC, PCIe, live radio at 491.52 MS/s, ORx1 input open)

* `tcfg-capture-check`: 16, 1000, 65536, 100000 and 4194304 samples of the ramp, no break in the sequence.
  4 M samples (16 MB) read in 160 ms.
* `--capture-shots`: all three sources capture 65536 samples; spectrum, waterfall and measurements drawn.
  JESD ORx shows the LO term at 0 MHz (-28.7 dBFS) and the noise floor; signal content not verified (no RF input).
* Not tested: capture while the ORx waterfall is streaming; Tx loopback content (Tx idle during the test);
  SFP / 1GbE readback; the waterfall has only been seen with a few rows.

After merging (development branch, not published here) (1b009ff): ctest 88/88, `tcfg-capture-check` and `--capture-shots` pass again.
Capture while the ORx stream runs (orx_drain at /8, 245 MB/s): the capture succeeds, the stream has 0 FPGA
overflows and no discontinuity (one sequence jump at its start from data left in the channel, also seen without
captures). While the stream runs, the page refuses a source other than the stream's, as intended.
