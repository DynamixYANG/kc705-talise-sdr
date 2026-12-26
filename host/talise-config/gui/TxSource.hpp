// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>

namespace tcfg {

// What each Tx channel is fed from. Set on the Tx page (Source dropdown), read by the Tx Injection page
// (which starts and stops the test signals) so both pages agree on who owns which channel.
struct TxSource {
    enum Kind { External = 0, Ddr = 1, Dds = 2, Nco = 3 };
    static inline int sel[2] = {External, External};
    static inline int ncoKhz = 10000; // Tx Injection page, "Talise Tx NCO" frequency

    static uint32_t mask(Kind k)
    {
        return (sel[0] == k ? 1u : 0u) | (sel[1] == k ? 2u : 0u);
    }
};

} // namespace tcfg
