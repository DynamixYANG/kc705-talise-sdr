// SPDX-License-Identifier: MIT
// AD9528 frequency planner for the AD9528 tab: computes every node frequency from the staged settings and
// flags datasheet-limit violations (advisory only, never blocks Apply). Defaults = current firmware
// (firmware/jesd-bringup/src/ad9528.c:129-187, radio_talise.c:217).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace tcfg {

enum class Ad9528Src { VCO = 0, VCXO = 1, SYSREF_VCO = 2, SYSREF_VCXO = 3 };
enum class Ad9528Drv { LVDS = 0, LVDS_BOOST = 1, HSTL = 2 };

struct Ad9528Out {
    std::string use;     // "FPGA REF_CLK", ...
    bool enabled = false;
    Ad9528Src src = Ad9528Src::VCO;
    unsigned div = 1;    // 1..256
    unsigned coarsePh = 0, fineDelay = 0;
    Ad9528Drv drv = Ad9528Drv::LVDS;
};

struct Ad9528Cfg {
    double refaHz = 0, refbHz = 0;       // 0 = absent
    bool refaEn = true, refbEn = false;
    unsigned refaDiv = 1, refbDiv = 1, n1 = 4;
    double vcxoHz = 122.88e6;
    unsigned cp1Ua = 5;
    bool pll2Doubler = false;
    unsigned r1 = 1, m1 = 3, n2 = 10;    // N2 = A + 4*B? we keep the product (feedback = M1 * N2)
    unsigned cp2Ua = 805;
    unsigned rpole2 = 900, rzero = 1850, cpole1Pf = 16;
    unsigned sysrefK = 64;               // SYSREF divider on the SYSREF source
    unsigned sysrefMode = 1;             // 0x402 pattern: 0 N-shot, 1 continuous, 2 PRBS, 3 stop
    unsigned nShot = 4;
    std::array<Ad9528Out, 14> out{};
    static Ad9528Cfg firmwareDefault();
};

struct Ad9528Plan {
    double pfd1Hz = 0, pfd2Hz = 0, vcoHz = 0, chanSrcHz = 0, sysrefSrcHz = 0, sysrefHz = 0;
    std::array<double, 14> outHz{};
    std::vector<std::string> violations; // advisory
    std::vector<std::string> nodeViolations; // node ids: "VCO", "PFD2", "OUT3", ...
};

Ad9528Plan planAd9528(const Ad9528Cfg &c);

} // namespace tcfg
