#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build the RAM-only JTAG ELF with a MicroBlaze GCC/Newlib toolchain, without an XSA.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$here/../.." && pwd)
jb="$root/firmware/jesd-bringup"
api="$jb/ext/no-OS/drivers/rf-transceiver/talise/api"
hal="$jb/ext/no-OS/projects/adrv9009/src/devices/adi_hal"
cc=${MB_CC:-microblaze-xilinx-elf-gcc}
out=${1:-"$here/build/jtag"}
target_flags=(-mlittle-endian -mxl-soft-mul -mxl-soft-div -msoft-float)
sources=("$here"/src/{main,rpc_server,use_case,radio_talise,board_management,board_iic}.c
         "$jb"/src/{board,spi,ad9528,jesd,talise_hal_kc705}.c
         "$here"/jtag/uart_syscalls.c)
inc=(-I"$root/common/include" -I"$here/src" -I"$jb/src" -I"$jb/build/gen" -I"$api" -I"$hal")
lib=()
[[ -z ${MB_NEWLIB_INCLUDE:-} ]] || inc+=(-isystem "$MB_NEWLIB_INCLUDE")
[[ -z ${MB_NEWLIB_LIB:-} ]] || lib+=(-L"$MB_NEWLIB_LIB")
[[ -f "$jb/build/gen/talise_config.c" && -f "$api/talise.h" ]] || {
    printf 'Run fetch_talise.sh and gen_sources.py under %s first.\n' "$jb" >&2
    exit 1
}
mkdir -p "$out"
tmp=$(mktemp -d "$out/.compile.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
common=("${target_flags[@]}" "${inc[@]}" -Os -ffunction-sections -fdata-sections -fno-common
        "-ffile-prefix-map=$root=.")
objects=()
for f in "${sources[@]}" "$api"/*.c "$jb"/build/gen/*.c "$here"/jtag/start.S; do
    obj="$tmp/$(basename "$f").o"
    "$cc" "${common[@]}" -std=gnu99 -c "$f" -o "$obj"
    objects+=("$obj")
done
"$cc" "${target_flags[@]}" -nostdlib -T "$here/jtag/kc705_ddr.ld" \
    -Wl,--gc-sections,-Map,"$tmp/kc705_cfgd.map" "${objects[@]}" "${lib[@]}" \
    -Wl,--start-group -lc -lm -lgcc -lnosys -Wl,--end-group -o "$tmp/kc705_cfgd.elf"
mv "$tmp/kc705_cfgd.map" "$tmp/kc705_cfgd.elf" "$out/"
printf 'DONE: %s/kc705_cfgd.elf\n' "$out"
