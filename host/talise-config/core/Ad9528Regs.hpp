// SPDX-License-Identifier: MIT
// AD9528 register encoder / decoder for the AD9528 tab Edit mode (contract §2 AD9528_STAGE takes (addr<<8)|value
// byte pairs). Field positions follow ADI no-OS drivers/frequency/ad9528/ad9528.h (AD9528_1B/2B/3B registers,
// multi-byte registers little-endian: lowest address = bits 7:0, as in the AD9528 datasheet register map).
// Only fields the GUI edits are encoded; every other bit is taken from the read-back image (read-modify-write),
// so the staged set is the minimal byte diff against the chip.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "Ad9528Model.hpp"

namespace tcfg {

using Ad9528Image = std::map<uint16_t, uint8_t>; // register address -> byte (from AD9528_REG_READ)

struct Ad9528Range {
    uint16_t addr, count;
};
// Register windows read by "Read All" (AD9528_REG_READ, count <= 256 each)
const std::vector<Ad9528Range> &ad9528ReadRanges();

// Decode the editable fields of an image into a config (fields missing from the image keep the value in base).
Ad9528Cfg ad9528Decode(const Ad9528Image &img, const Ad9528Cfg &base);
// Encode cfg over img; returns the (addr<<8)|value pairs of bytes that differ from img. what[] gets one
// human-readable line per changed register ("0x305 OUT1 div 5 -> 6").
std::vector<uint32_t> ad9528Encode(const Ad9528Cfg &cfg, const Ad9528Image &img, std::vector<std::string> *what = nullptr);
// Image a fresh chip would have after the firmware's ad9528_setup() (for tests and the offline view).
Ad9528Image ad9528ImageFrom(const Ad9528Cfg &cfg);

} // namespace tcfg
