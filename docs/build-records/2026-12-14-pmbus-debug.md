# PMBus polling and the KC705 power drop: review (2026-12-14)

## What is established
* With polling on, FW v1.3 powered the board's rails down 5 times within about 10 minutes; without polling it ran
  20 min (bench record in `2026-12-14-tx-injection.md`). No UCD9248 fault was logged.
* The bus has transaction errors: PMBUS_ERR recorded failing PAGE writes (not-acknowledge and timeout) also with
  the older FW 08945ea, and early after the second reboot 66 of 5893 rail samples were garbled.

## Defects found by review
1. `axi_iic_pmbus` was built with C_SCL_INERTIAL_DELAY = 0 and C_SDA_INERTIAL_DELAY = 0: no glitch filter on an
   open-drain bus that goes through a level translator.
2. No PEC on writes or reads, so a corrupted byte is acted on.
3. On a bus error the controller was soft-reset at once, possibly in the middle of a transfer.
4. The only write is PAGE (command 0x00), one bit from OPERATION (0x01). Whether a corrupted write can switch a
   rail off depends on ON_OFF_CONFIG, which has not been read on this board.

## Not established
Which transaction switches the rails off, and why v1.3 dropped while FW 08945ea ran for more than an hour with the
same polling code.

## Change (recorded before compile)
* FW: PEC on every transfer (the UCD9248 ignores a write with a bad PEC and reads are checked); wait for the bus to
  go idle before resetting the controller. Polling stays **off** by default (`KC705_PMBUS_POLL=0`).
* Block design (next bitstream, not built now): inertial delay 30 clocks (300 ns) on SCL and SDA.
* Expected: host check of the CRC passes, FW builds with polling off and on. No board run.

## To confirm on the board before polling is turned on again (read-only, no PAGE write)
ON_OFF_CONFIG (0x02), OPERATION (0x01), STATUS_CML (0x7E) and STATUS_BYTE (0x78) of 0x34 to 0x36.

Result: host compile check and firmware build pass with polling on and off; CRC reference value 0xF4 matches.
Not run on the board. The block design change needs the next synthesis.

## Read-only check on the board (2026-12-14 evening, v1.4 booted from flash, over JTAG, no PAGE write)
| | 0x34 | 0x35 | 0x36 |
|---|---|---|---|
| PAGE (as found) | 1 | 0 | 0 |
| ON_OFF_CONFIG | 0x00 | 0x00 | 0x00 |
| OPERATION | 0x40 | 0x40 | 0x40 |
| CAPABILITY (PEC, 400 kHz) | 0xB0 | 0xB0 | 0xB0 |
| STATUS_CML | 0x00 | 0x00 | 0x00 |
| 100 x VOUT_MODE with PEC | 100 ok | 100 ok | 100 ok |

* ON_OFF_CONFIG = 0x00: the rails ignore OPERATION and CONTROL. A PAGE write corrupted into OPERATION can
  therefore not switch these rails off (checked on one page per controller).
* At JTAG pace (milliseconds between transactions) the bus is clean: 300 reads, no error, no CML. The SCL rate is
  the same as the firmware's, so the likelier difference is the pacing: the firmware sent 5 to 6 transactions back
  to back every 90 ms. Likely, not proven: the UCD9248 does not keep up and resets or stops its outputs without
  logging a fault. 300 reads are too few to exclude a signal problem.

## Change before the next compile
At least 2 ms between a STOP and the next START, and one rail per second instead of one per 90 ms. Polling stays
off by default. Expected: builds pass with polling on and off. Turning it on needs a soak run on the board.

Result: both builds pass. Polling-on ELF for the soak run: ~/kc705_builds/pmbus-poll-test.elf (host PC). Not run.

## Soak run with polling on (approved by the author, 2026-12-14 18:46Z)
* Image: `~/kc705_builds/pmbus-poll-test.elf` ((development branch, not published here), KC705_PMBUS_POLL=1: PEC, 2 ms gap, one rail per
  second), loaded over JTAG with `tools/board-test/pmbus_soak.tcl`. No flash write: a power cycle returns v1.4.
* Expected: 35 min without the rails dropping, PMBUS_VALID covering all 11 rails, no or rare PMBUS_ERR.
* If the board powers off: the author power-cycles it; polling stays off.

## Result of the soak run
* Ran 20:54:00 to 21:11 (host PC time), 17 min, then stopped on the author's word that this is enough (plan was 35 min).
  The board did not power off. Log: `logs/2026-12-14-pmbus-soak.log`.
* All 11 rails read; 90 rounds in 1028 s. One round (21:05:46) lost one rail.
* PMBus errors still occur now and then. Seen in PMBUS_ERR (only the last one is kept, so no total count):
  PEC mismatch on READ_TEMPERATURE_1 (0x34, 0x35) and READ_IOUT (0x34), and a PAGE write not acknowledged (0x34).
  PEC catches the bad reads.
* Afterwards polling was switched off in the running image (`have_pmbus` = 0 over JTAG); PMBUS_SEQ stopped
  advancing. A power cycle boots v1.4 from flash.
* Meaning: with PEC and pacing, 17 min without a drop, longer than the v1.3 failures (1 to 10 min). This is one
  run, shorter than planned, and the signal errors remain, so the cause is not proven and polling stays off by
  default. Next: a longer run (hours), and the I2C glitch filter in the next bitstream.

## Error cause: bench run (asked by the author, 2026-12-14 19:17Z)
`tools/board-test/pmbus-bench/` (standalone MicroBlaze program, JTAG only, no flash write; PAGE writes with PEC and
reads). Recorded before compile. 20000 transactions per setting: SCL 25/50/100/200/400 kHz (AXI IIC timing
registers, scaled from the 100 kHz defaults) and gaps of 0, 200 us, 2 ms. Expected: errors that follow the gap
point at the UCD9248 being busy; errors that follow the SCL rate or stay per byte point at the bus signal
(no glitch filter in this bitstream). Risk: the board may power off; it then boots v1.4 from flash.

### Bench result (log: `logs/2026-12-14-pmbus-bench.log`)
| SCL | gap 2 ms | gap 200 us | gap 0 |
|---|---|---|---|
| 100 kHz | 0 / 20k | 2 / 20k | 0 / 40k |
| 50 kHz | 0 / 20k | | 0 / 20k |
| "25 kHz" (ran at about 50 kHz) | 0 / 20k | | 0 / 20k |
| 200 kHz | 0 / 20k | | 2 / 20k |
| 400 kHz | 1 / 20k | | 1 / 20k |

* 6 errors in 240 000 transactions (PEC mismatch 2, not-acknowledged PAGE write 2, timeout 2). No power drop,
  including 40 000 back-to-back transactions at 100 kHz (about 2800 per second; the firmware does about 6).
* The read rate is not the cause, and the errors do not follow the SCL rate clearly. The "UCD9248 busy" guess of
  the earlier section is not supported.
* The errors are sporadic. A signal cause (no glitch filter) is likely but not proven. The error rate seen in the
  soak with the radio firmware was higher than here; why is not known.
* The power drop of v1.3 is not reproduced by traffic alone. What v1.3 did differently: no PEC, and an immediate
  controller reset on an error, in the middle of a transfer. Not proven to be the cause.
* The 25 kHz setting read back the same transfer time as 50 kHz (the timing registers appear to truncate).
* Afterwards the v1.4 firmware ELF (6fa2ea8) was loaded again over JTAG.

## FW v1.5: PMBus polling on (the author, 2026-12-14 19:45Z: no more tests, release and write to flash)
Change, recorded before compile:
* `KC705_PMBUS_POLL` default 1; one retry per PMBus transaction; counters `pmbus_errors` (failed attempts) and
  `pmbus_failures` (failed after the retry), readable over JTAG; version 0x00010500.
* Includes what (development branch, not published here) already has: PEC, reset only on an idle bus, 2 ms gap, one rail per second (a full
  set of rails every 11 s), and everything in v1.3/v1.4 (DDR3 replay source fix, TX_SRC/TX_DDS/TX_NCO).
* Bitstream unchanged (66c99bc): the I2C glitch filter is NOT in it.
Expected: build passes; after writing flash the board boots v1.5, the radio comes up as with v1.4, all 11 rails read.
Known risk (accepted by the author): the only run with polling on and these fixes was 17 min. If the board powers off,
v1.4 is restored by writing its flash set back (`~/kc705_builds/6fa2ea8-m910x/flash`) over JTAG.

### v1.5 on the board (2026-12-14 21:49-21:55 host PC time)
* Pre-release `board-66c99bc-fw1.5`.
* Flash backup first (`~/kc705_builds/v15-m910x/flash_backup.bin`, md5 ce3d08689b770591248280ed984b4acd): bit and
  firmware parts identical to the v1.4 image, so SW13 selects the region the board boots from.
* v1.5 written, Program/Verify passed, booted from flash. Over JTAG: radio step 9 READY, FW_FEATURES has PMBUS,
  all 11 rails valid (VCCINT 1.004 V, 6.75 A). PMBus: 2 failed attempts, 1 failure after retry (NACK on READ_VOUT,
  0x35) in the first minutes.
* PCIe check after a warm reboot: see below.
* After the author rebooted the host PC (21:55): PCIe works, radio READY, PMBus rails readable over PCIe; `talise-gui` and the desktop
  shortcut start the GUI, which connects to the board (FW 0x00010500). The Monitor page polls only the rails that are ticked.

## v1.5 lost power too (2026-12-14 22:10:04)
The kernel log of the host PC shows the KC705's FT2232 (JTAG) leaving the USB bus at 22:10:04, about 20 minutes after
v1.5 booted from flash at 21:49 (PCIe then read all ones). So PEC, the retry and the pacing do not prevent the drop;
the 17-minute soak was too short. The bench (PMBus traffic alone, no radio firmware) did not drop: what the radio
firmware adds is not known. Polling is off again by default from v1.6.
