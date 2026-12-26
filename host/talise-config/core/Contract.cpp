// SPDX-License-Identifier: MIT
#include "Contract.hpp"

#include <cmath>

namespace tcfg::contract {

uint32_t rateQ(double bps, uint32_t clk)
{
    if (!clk) clk = kDefaultPktClkHz;
    const double q = std::round(bps / 8.0 / double(clk) * 16777216.0);
    return q <= 0 ? 0 : q >= 4294967295.0 ? 0xFFFFFFFFu : uint32_t(q);
}

double rateQToBps(uint32_t q, uint32_t clk)
{
    if (!clk) clk = kDefaultPktClkHz;
    return double(q) / 16777216.0 * double(clk) * 8.0;
}

} // namespace tcfg::contract
