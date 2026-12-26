# 2026-12-25 Firmware with SYS.RATE_RX / SYS.RATE_ORX, flash on t14c

Approval: 作者, 2026-12-25 08:36Z, "烧啊，我不是确认了", in reply to the coordinator's question whether to flash the new firmware.

## What
- FPGA image unchanged: t14c (943ee8d), bit = `~/kc705_builds/t14c/release/system_top_boot.bit` (the same file that is on the board). Bootloader `kc705_boot.elf` identical to t14c's.
- Firmware: v1.7 plus the two register writes after profile load (source commit a700d8e on （开发分支，未随本 repo 发布）). ELF sha256 d13d9a4d…c5ec (md5 364c5eb0…), flash image `kc705_cfgd_flash.bin` sha256 6de7a033…0f90 (577700 bytes). Built with `build_fw.tcl` / `build_boot.tcl` against the t14c XSA (sha256 f95c2cee…665a).
- Staged in `~/kc705_builds/t14c-fwrate/release/` (SHA256SUMS there).

## Expectations
- After `program_flash.tcl` (verify on) and a warm reboot of the host PC: GIT_HASH 0x943EE8D8, FEATURES 0xFEFF, `SYS.RATE_ORX` = 491520000, `SYS.RATE_RX` = the Rx profile rate (0 for the ADRV9008-2 profile), radio READY after power-up init, JESD Tx/ORx linked, Receive page shows JESD rate and stream MB/s.
- Rollback: `~/kc705_builds/t14c/release/` (mcs `kc705_flash.mcs`, `kc705_boot` bit and the old `kc705_cfgd_flash.bin`, sha256 in its SHA256SUMS), same procedure. Older chain: t14b → t13c → t13b → t13.

## Result (2026-12-25 10:40 local)
`program_flash.tcl` on `~/kc705_builds/t14c-fwrate/release`: erase, program and verify successful (log `program_flash.out` there), FPGA booted from flash. host PC warm reboot follows; post-reboot checks listed above.

## Post-reboot check (2026-12-25 ~11:15 local)
host PC rebooted 10:44. GIT_HASH 0x943ee8d8, FEATURES 0xFEFF, radio READY, JESD linked, `SYS.RATE_RX` = 245760000, `SYS.RATE_ORX` = 491520000 (new firmware running). Receive page on the board: ORx mode "JESD 491.52 MSPS · ÷1 · host 491.52 MSPS · 1966 MB/s (1 slot)", Rx mode "JESD 245.76 MSPS · ÷1 · host 245.76 MSPS · 1966 MB/s (2 slots)"; Rx/ORx switch and two-slot capture tests pass again, state restored (MODE 0, CHAN_MASK 1, SRC 0, DECIM 0, ORx on).
Follow-up in the GUI (commit after this record): streaming limit shown for ORx at 491.52 MSPS (÷2 or more) as well as Rx two slots (÷4 or more), warning text and greyed DECIM entries; Receive capture uses `SYS.RATE_RX` for the Rx rate axis.
