// SPDX-License-Identifier: MIT
/* Use case presets for the ADRV9008-2 (2 Tx, one ORx path fed from ORx1 or ORx2).
 *
 * Notes (public datasheet / UG-1295 / Talise API headers):
 *   - only one ORx input is active at a time; ORx1 + ORx2 together is not supported
 *   - the ORx LO is the RF PLL or the AUX PLL (obsRxLoSource)
 *   - the AUX PLL is set with TALISE_setRfPllFrequency(AUX_PLL), radio off only
 *   - Tx LOL / QEC tracking use the ORx path (public API: some tracking cals need the AuxLO)
 * Inferences (to confirm in TES / on the board) are marked "inferred".
 */
#include "radio.h"

#include "kc705/kc705_rpc_ops.h"

/* Tx-side init cals that need no ORx (internal loopback) */
#define TX_INIT_CALS                                                                                         \
    (KC705_TAL_TX_BB_FILTER | KC705_TAL_ADC_TUNER | KC705_TAL_TX_ATTENUATION_DELAY | KC705_TAL_FLASH_CAL |   \
     KC705_TAL_TX_LO_LEAKAGE_INTERNAL | KC705_TAL_TX_QEC_INIT | KC705_TAL_LOOPBACK_RX_LO_DELAY |             \
     KC705_TAL_LOOPBACK_RX_RX_QEC_INIT | KC705_TAL_TX_DAC)
/* ORx-side init cals */
#define ORX_INIT_CALS                                                                                        \
    (KC705_TAL_ADC_TUNER | KC705_TAL_TIA_3DB_CORNER | KC705_TAL_DC_OFFSET | KC705_TAL_FLASH_CAL |            \
     KC705_TAL_ORX_QEC_INIT | KC705_TAL_ADC_STITCHING)

const kc705_use_case_t kc705_use_cases[] = {
    /* 2 Tx, ORx on the Tx LO for DPD feedback. Wide ORx (450 MHz) gives the most DPD bandwidth;
     * then only one ORx input can be used, so both Tx go through an external switch into it
     * All tracking cals run in the ORx-off windows. */
    {"dpd_2t1r", "2T1R DPD, ORx on Tx LO", "tx491_orx491",
     {0x3u, 1u, KC705_ORX1, KC705_LO_RF_PLL}, KC705_DEFAULT_INIT_CALS, KC705_DEFAULT_TRACK_CALS},

    /* 2 Tx, ORx on its own LO (AUX PLL), e.g. as an FDD receive path.
     * Limits: AUX LO can only change with the radio off. The AUX LO range is not stated in the public
     * datasheet or API headers: verify it on the board before relying on it.
     * Tx LOL / QEC tracking are off: they need the ORx on the Tx feedback and LOL tracking takes the
     * AUX LO itself - inferred that they cannot share it with a user ORx at another frequency.
     * ORx NF is about 15 dB (measured), not a low-noise receiver. 200 MHz ORx so the input can switch live. */
    {"fdd_2t1r_split", "2T1R FDD, ORx on AUX LO", "tx245_orx245",
     {0x3u, 1u, KC705_ORX1, KC705_LO_AUX_LO}, KC705_DEFAULT_INIT_CALS, KC705_TRACK_ORX1_QEC | KC705_TRACK_ORX2_QEC},

    /* 1 Tx + ORx, narrow profile, Tx2 off (lower power) */
    {"lp_1t1r", "1T1R low power, Tx1 + ORx", "tx245_orx245",
     {0x1u, 1u, KC705_ORX1, KC705_LO_RF_PLL}, KC705_DEFAULT_INIT_CALS,
     KC705_TRACK_ORX1_QEC | KC705_TRACK_ORX2_QEC | KC705_TRACK_TX1_LOL | KC705_TRACK_TX1_QEC},

    /* ORx only, Tx off: Tx init cals skipped (inferred safe with tx.txChannels = TAL_TXOFF) */
    {"orx_only", "1R, ORx only", "tx245_orx245",
     {0x0u, 1u, KC705_ORX1, KC705_LO_RF_PLL}, ORX_INIT_CALS, KC705_TRACK_ORX1_QEC | KC705_TRACK_ORX2_QEC},

    /* Tx1 only, no ORx: init cals over the internal loopback only, no tracking (needs ORx) */
    {"tx_only", "1T, Tx1 only", "tx245_orx245",
     {0x1u, 0u, KC705_ORX1, KC705_LO_RF_PLL}, TX_INIT_CALS, 0u},
};

const unsigned kc705_use_case_count = sizeof(kc705_use_cases) / sizeof(kc705_use_cases[0]);
