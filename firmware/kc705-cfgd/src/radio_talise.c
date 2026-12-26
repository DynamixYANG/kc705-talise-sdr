// SPDX-License-Identifier: MIT
/* kc705-cfgd radio backend: real ADRV9008-2 through the ADI Talise API (see radio_talise.h).
 *
 * The call order is the one firmware/jesd-bringup/src/main.c uses on the board (clocks_up,
 * talise_bringup, tx_link_start, radio_on), cut into the steps of rpc_server.c:
 *   CLOCKS       AD9528 PLL2 245.76 MHz + SYSREF 960 kHz, axi_clkgen, transceivers, FPGA JESD cores
 *   TALISE_INIT  use case -> talInit, TALISE_openHw / resetDevice / initialize, CLKPLL, multi-chip sync
 *   ARM_LOAD     TALISE_initArm, stream image, TaliseTxArmFirmware.bin, checksum, versions
 *   RF_PLL       TALISE_setRfPllFrequency(RF_PLL), PLL lock
 *   INIT_CALS    Tx -> ORx mapping, TALISE_runInitCals, polled with TALISE_checkInitCalComplete
 *   JESD_LINK    framer B (ORx) with SYSREF, then the Tx link (deframer A) with up to 5 retries
 *   LINK_CHECK   FPGA cores in DATA, deframer status 0x86 (mask 0xF7)
 *   TRACK_CALS   TALISE_enableTrackingCals (radio off), then radio on with the stored gains
 * Talise calls that need the radio off (RF PLL, init cals, tracking cal mask) pause and resume it.
 */
#include "radio_talise.h"

#include <string.h>

#include "ad9528.h"
#include "adi_hal.h"
#include "board.h"
#include "jesd.h"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc_ops.h"
#include "kc705/kc705_rpc.h"
#include "spi.h"
#include "management.h"
#include "board_management.h"
#include "talise.h"
#include "talise_arm.h"
#include "talise_arm_macros.h"
#include "talise_cals.h"
#include "talise_config.h"
#include "talise_error.h"
#include "talise_gpio.h"
#include "talise_jesd204.h"
#include "talise_radioctrl.h"
#include "talise_reg_addr_macros.h"
#include "talise_rx.h"
#include "talise_tx.h"

extern uint8_t armBinary[];
extern const uint32_t armBinary_size;
extern uint8_t streamBinary[];

#define R(ctx) ((kc705_radio_talise_t *)(ctx))
#define LOG cprintf

#define TX_ATTEN_MAX_MDB 41950u
#define TX_ATTEN_STEP_MDB 50u
#define TX_ATTEN_DEFAULT_MDB 30000u /* start low, as jesd-bringup does */
#define ORX_GAIN_DEFAULT 255u
#define ORX_GAIN_MIN_FALLBACK 195u
#define LO_MIN_HZ 75000000ull
#define LO_MAX_HZ 6000000000ull
#define TX_LINK_RETRIES 5
#define INIT_CAL_TIMEOUT_MS 60000u

/* FPGA link parameters; must match talInit.jesd204Settings and adrv9008_bd.tcl (as in jesd-bringup) */
static const struct jesd_link_cfg tx_cfg = {.lanes = 4, .F = 2, .K = 32, .M = 4, .N = 14, .NP = 16,
                                            .CS = 2, .HD = 1, .subclass = 1, .scramble = 1};
static const struct jesd_link_cfg orx_cfg = {.lanes = 2, .F = 2, .K = 32, .M = 2, .N = 16, .NP = 16,
                                             .CS = 0, .HD = 1, .subclass = 1, .scramble = 1};

static int hal_dummy;

#define TPL_DAC_CHANNEL(converter) (TX_TPL_BASE + 0x400u + 0x40u * (converter))
#define TPL_DAC_SEL 0x18u
#define TPL_DAC_SYNC 0x44u
/* system_top.v maps Talise GPIO4..7 to AXI GPIO bank 2 bits 14..11. */
#define G_TX_ATTEN_PINS (0xFu << 11)

static void drive_gpio(uint32_t pins, uint32_t values)
{
    gpio_set(pins, values);
    reg_wr(GPIO_BASE + GPIO2_TRI, reg_rd(GPIO_BASE + GPIO2_TRI) & ~pins);
}

static void tx_source(uint32_t channel, uint32_t source)
{
    reg_wr(TPL_DAC_CHANNEL(2 * channel) + TPL_DAC_SEL, source);
    reg_wr(TPL_DAC_CHANNEL(2 * channel + 1) + TPL_DAC_SEL, source);
}

uint32_t kc705_radio_talise_time_us(void *ctx)
{
    kc705_radio_talise_t *r = R(ctx);
    const uint32_t now = ticks();
    r->timer_elapsed += (uint32_t)(now - r->timer_last);
    r->timer_last = now;
    return (uint32_t)(r->timer_elapsed / TICKS_PER_US);
}

/* ---- helpers -------------------------------------------------------------------------------------- */

static void idle(kc705_radio_talise_t *r)
{
    if (r->idle) r->idle(r->idle_arg);
}

static void wait_ms(kc705_radio_talise_t *r, uint32_t ms)
{
    while (ms--) {
        delay_ms(1);
        idle(r);
    }
}

/* a Talise call that failed: log it and return its recovery action as the HW_ERROR code */
static int tal_fail(const char *what, uint32_t action)
{
    LOG("  [FAIL] %s -> recovery action %u\r\n", what, (unsigned)action);
    return (int)(action & 0xFF ? action & 0xFF : 0xFF);
}
#define TAL(call)                                                                                            \
    do {                                                                                                     \
        uint32_t _a = (call);                                                                                \
        if (_a != TALACT_NO_ACTION) return tal_fail(#call, _a);                                              \
    } while (0)

static taliseTxChannels_t tx_channels(uint32_t mask)
{
    switch (mask & 3u) {
    case 1: return TAL_TX1;
    case 2: return TAL_TX2;
    case 3: return TAL_TX1TX2;
    default: return TAL_TXOFF;
    }
}

static taliseObsRxChannels_t orx_channel(uint32_t input) { return input == KC705_ORX2 ? TAL_ORX2 : TAL_ORX1; }

static taliseRxORxChannels_t orx_enable_bits(const kc705_radio_cfg_t *c)
{
    if (!c->orx_enable) return TAL_RXOFF_EN;
    return c->orx_input == KC705_ORX2 ? TAL_ORX2_EN : TAL_ORX1_EN;
}

/* Tx channel whose output the ORx observes for the external-loopback init cals and Tx tracking */
static int tx_orx_mapping(const kc705_radio_cfg_t *c)
{
    taliseTxToOrxMapping_t m = (c->tx_mask & 1u) ? TAL_MAP_TX1_ORX : (c->tx_mask & 2u) ? TAL_MAP_TX2_ORX : TAL_MAP_NONE;
    if (c->orx_input == KC705_ORX2) return (int)TALISE_setTxToOrxMapping(&talDevice, m != TAL_MAP_NONE, TAL_MAP_NONE, m);
    return (int)TALISE_setTxToOrxMapping(&talDevice, m != TAL_MAP_NONE, m, TAL_MAP_NONE);
}

static uint8_t orx_gain_min(void)
{
    uint8_t m = talDevice.devStateInfo.gainIndexes.orx1MinGainIndex;
    return m ? m : ORX_GAIN_MIN_FALLBACK;
}

static uint8_t orx_gain_max(void)
{
    uint8_t m = talDevice.devStateInfo.gainIndexes.orx1MaxGainIndex;
    return m ? m : 255u;
}

/* The installed ARM stream leaves the active ORx LO mux on the preset
 * after the rising edge, even after setOrxLoSource. Apply the chosen
 * setting to the active path after enable and check the Talise readback. */
static int apply_orx_lo(kc705_radio_talise_t *r)
{
    if (!r->cfg.orx_enable) return 0;
    const uint8_t mask = r->cfg.orx_input == KC705_ORX2 ? 8 : 4;
    uint8_t mux;
    if (spi_reg_read(0, TALISE_ADDR_LO_MUX_CONFIG, &mux)) return RT_E_PLL;
    const uint8_t want = (uint8_t)((mux & ~mask) | (r->cfg.orx_lo == KC705_LO_AUX_LO ? mask : 0));
    if (want != mux && spi_reg_write(0, TALISE_ADDR_LO_MUX_CONFIG, want)) return RT_E_PLL;
    taliseObsRxLoSource_t one, two;
    TAL(TALISE_getOrxLoSource(&talDevice, &one, &two));
    const taliseObsRxLoSource_t expect = r->cfg.orx_lo == KC705_LO_AUX_LO ? TAL_OBSLO_AUX_PLL : TAL_OBSLO_RF_PLL;
    return (r->cfg.orx_input == KC705_ORX2 ? two : one) == expect ? 0 : RT_E_PLL;
}

static int radio_on(kc705_radio_talise_t *r)
{
    for (unsigned ch = 0; !r->nco_active && !r->atten_gpio && ch < 2; ++ch)
        TAL(TALISE_setTxAttenuation(&talDevice, ch ? TAL_TX2 : TAL_TX1,
            (r->cfg.tx_mask & (1u << ch)) ? r->tx_atten_mdb[ch] : TX_ATTEN_MAX_MDB));
    if (r->cfg.orx_enable)
        TAL(TALISE_setObsRxManualGain(&talDevice, orx_channel(r->cfg.orx_input), r->orx_gain[r->cfg.orx_input]));
    TAL((uint32_t)tx_orx_mapping(&r->cfg));
    TAL(TALISE_radioOn(&talDevice));
    r->radio_on = 1;
    const uint32_t enable = TALISE_setRxTxEnable(&talDevice, orx_enable_bits(&r->cfg), tx_channels(r->cfg.tx_mask));
    if (enable != TALACT_NO_ACTION) {
        if (TALISE_radioOff(&talDevice) == TALACT_NO_ACTION) r->radio_on = 0;
        return tal_fail("TALISE_setRxTxEnable", enable);
    }
    const int lo = apply_orx_lo(r);
    if (lo && TALISE_radioOff(&talDevice) == TALACT_NO_ACTION) r->radio_on = 0;
    return lo;
}

static int radio_pause(kc705_radio_talise_t *r)
{
    int was = r->radio_on;
    if (was) {
        TALISE_radioOff(&talDevice);
        r->radio_on = 0;
    }
    return was;
}

static int radio_resume(kc705_radio_talise_t *r, int was) { return was ? radio_on(r) : 0; }

static int pll_wait(kc705_radio_talise_t *r, uint8_t mask, uint32_t ms)
{
    uint8_t pll = 0;
    while (ms--) {
        if (TALISE_getPllsLockStatus(&talDevice, &pll) == TALACT_NO_ACTION && (pll & mask) == mask) return 0;
        wait_ms(r, 1);
    }
    LOG("  [FAIL] PLL lock: status 0x%x, want 0x%x\r\n", pll, mask);
    return RT_E_PLL;
}

/* ---- Tx link (deframer A), verbatim sequence of jesd-bringup tx_link_start ---- */

static int tx_link_ok(uint16_t *defr)
{
    uint32_t st = jesd_link_state(TX_JESD_BASE);
    uint16_t d = 0;
    TALISE_readDeframerStatus(&talDevice, TAL_DEFRAMER_A, &d);
    if (defr) *defr = d;
    return (st & 3) == 3 && (st & 0x10) && (d & 0xF7) == 0x86;
}

static int tx_link_start(kc705_radio_talise_t *r, int attempt)
{
    uint8_t phy = 0;
    uint16_t d = 0;
    int i;
    jesd_enable(TX_JESD_BASE, 0);
    TALISE_enableSysrefToDeframer(&talDevice, TAL_DEFRAMER_A, 0);
    TALISE_enableDeframerLink(&talDevice, TAL_DEFRAMER_A, 0);
    wait_ms(r, 1);
    jesd_enable(TX_JESD_BASE, 1);
    TALISE_enableDeframerLink(&talDevice, TAL_DEFRAMER_A, 1);
    ADIHAL_spiReadByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, &phy);
    ADIHAL_spiWriteByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, phy & ~0x80);
    ADIHAL_spiWriteByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, phy);
    wait_ms(r, 1);
    TALISE_enableSysrefToDeframer(&talDevice, TAL_DEFRAMER_A, 1);
    ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_CONT_ON);
    wait_ms(r, 10);
    ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_CONT_OFF);
    for (i = 0; i < 20; i++) {
        wait_ms(r, 5);
        if (tx_link_ok(&d)) {
            if (attempt) LOG("    Tx link up on retry %d\r\n", attempt);
            return 0;
        }
    }
    LOG("  [WARN] Tx link not up (attempt %d): FPGA state 0x%02x, deframer 0x%04x%s\r\n", attempt,
        (unsigned)jesd_link_state(TX_JESD_BASE), d, (d & 0x10) ? " FS lost" : "");
    return -1;
}

static int orx_link_ok(void) { return (jesd_link_state(ORX_JESD_BASE) & 3) == 3; }

/* ---- bring-up steps ------------------------------------------------------------------------------- */

static int rt_clocks_init(void *c)
{
    kc705_radio_talise_t *r = R(c);
    uint32_t id = 0;
    struct ad9528_cfg cc = {.dev_clk_hz = 245760000u, .sysref_hz = 960000u};

    radio_pause(r);
    r->clocks_up = r->talise_up = r->arm_up = r->linked = 0;
    jesd_enable(TX_JESD_BASE, 0);
    jesd_enable(ORX_JESD_BASE, 0);

    LOG("[1] AD9528 245.76 MHz / SYSREF 960 kHz, axi_clkgen, transceivers, JESD cores\r\n");
    if (ad9528_reset_and_id(&id)) {
        LOG("  [FAIL] AD9528 chip ID 0x%08x\r\n", (unsigned)id);
        return RT_E_AD9528;
    }
    if (kc705_clock_setup(&cc)) {
        LOG("  [FAIL] AD9528 PLL2 did not lock\r\n");
        ad9528_print_status();
        return RT_E_AD9528;
    }
    ad9528_sysref_stop();
    if (clkgen_enable()) {
        LOG("  [FAIL] axi_clkgen MMCM not locked\r\n");
        return RT_E_CLKGEN;
    }
    if (xcvr_reset(TX_XCVR_BASE, "tx_xcvr (QPLL)") || xcvr_reset(ORX_XCVR_BASE, "orx_xcvr")) return RT_E_XCVR;
    tpl_enable();
    /* Tx TPL data select: DAC_DDS_SEL (REG_CHAN_CNTRL_7) resets to 0 = the TPL's own DDS, whose scale is 0, so the
     * ADRV9008 got zeros whatever dp_core played (H2C stream or DDR3 burst). Also undoes a TX_SRC = DDS. */
    for (unsigned ch = 0; ch < 2u; ch++) tx_source(ch, KC705_TX_SRC_DMA);
    if (jesd_tx_setup(&tx_cfg) || jesd_rx_setup(ORX_JESD_BASE, &orx_cfg)) return RT_E_JESDCFG;
    r->clocks_up = 1;
    return 0;
}

static int rt_talise_init(void *c, const kc705_profile_t *p, const kc705_radio_cfg_t *cfg)
{
    kc705_radio_talise_t *r = R(c);
    uint8_t pll = 0, mcs = 0;
    r->mcs_valid = 0;
    (void)p; /* one profile: talInit as generated by gen_sources.py */

    if (!r->clocks_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (cfg->orx_input > KC705_ORX2 || cfg->tx_mask > 3u) return -(int)KC705_RPC_ST_BAD_ARG;
    radio_pause(r);
    r->talise_up = r->arm_up = r->linked = 0;
    r->track_mask = 0;
    r->chip_info_valid = 0;
    r->arm_version = 0;
    r->nco_active = 0;
    r->eye_valid = 0;
    r->atten_gpio = 0;
    r->atten_step_mdb = 50;
    jesd_enable(TX_JESD_BASE, 0);
    jesd_enable(ORX_JESD_BASE, 0);

    r->cfg = *cfg;
    r->calibrated_lo_hz[0] = r->calibrated_lo_hz[1] = 0;
    r->retune_cal_mask = 0;
    /* Talise rejects runtime enables for paths omitted from the initialization mask.
     * Configure both Tx paths and exactly one ORx input. radio_on() applies the use case's
     * operating mask after the full clock/link/calibration sequence. */
    talInit.tx.txChannels = TAL_TX1TX2;
    talInit.obsRx.obsRxChannelsEnable = orx_channel(cfg->orx_input);
    talInit.obsRx.obsRxLoSource = cfg->orx_lo == KC705_LO_AUX_LO ? TAL_OBSLO_AUX_PLL : TAL_OBSLO_RF_PLL;

    LOG("[2] ADRV9008: TALISE_initialize (Tx mask %u, ORx%u %s, ORx LO %s)\r\n", (unsigned)cfg->tx_mask,
        (unsigned)cfg->orx_input + 1, cfg->orx_enable ? "on" : "off", cfg->orx_lo == KC705_LO_AUX_LO ? "AUX" : "RF");
    talDevice.devHalInfo = &hal_dummy;
    TAL(TALISE_openHw(&talDevice));
    TAL(TALISE_resetDevice(&talDevice));
    TAL(TALISE_initialize(&talDevice, &talInit));
    r->talise_up = 1;
    if (TALISE_getProductId(&talDevice, &r->product_id) == TALACT_NO_ACTION &&
        TALISE_getDeviceRev(&talDevice, &r->device_rev) == TALACT_NO_ACTION)
        r->chip_info_valid = 1;
    {
        uint32_t api[4] = {0};
        if (TALISE_getApiVersion(&talDevice, &api[0], &api[1], &api[2], &api[3]) == TALACT_NO_ACTION)
            r->api_version = ((api[0] & 0xFF) << 24) | ((api[1] & 0xFF) << 16) | ((api[2] & 0xFF) << 8) | (api[3] & 0xFF);
    }
    TAL(TALISE_getPllsLockStatus(&talDevice, &pll));
    if (!(pll & 1)) {
        LOG("  [FAIL] CLKPLL not locked\r\n");
        return RT_E_CLKPLL;
    }
    TAL(TALISE_enableMultichipSync(&talDevice, 1, &mcs));
    ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_PULSE);
    wait_ms(r, 1);
    ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_PULSE);
    if (TALISE_enableMultichipSync(&talDevice, 0, &mcs) == TALACT_NO_ACTION) {
        r->mcs_status = mcs;
        r->mcs_valid = 1;
    }
    LOG("    CLKPLL locked, MCS status 0x%02x (%s)\r\n", mcs, ((mcs & 0x0B) == 0x0B) ? "ok" : "INCOMPLETE");
    return 0;
}

static int rt_arm_load(void *c)
{
    kc705_radio_talise_t *r = R(c);
    uint32_t api[4] = {0};
    uint8_t rev = 0;
    taliseArmVersionInfo_t arm;

    if (!r->talise_up) return -(int)KC705_RPC_ST_NOT_READY;
    LOG("[3] ARM: stream + firmware (%u bytes)\r\n", (unsigned)armBinary_size);
    TAL(TALISE_setDacFullScale(&talDevice, r->dac_boost_staged ? TAL_DACFS_3DB : TAL_DACFS_0DB));
    r->dac_boost_applied = r->dac_boost_staged;
    TAL(TALISE_initArm(&talDevice, &talInit));
    TAL(TALISE_loadStreamFromBinary(&talDevice, &streamBinary[0]));
    TAL(TALISE_loadArmFromBinary(&talDevice, &armBinary[0], armBinary_size));
    TAL(TALISE_verifyArmChecksum(&talDevice));
    memset(&arm, 0, sizeof(arm));
    TALISE_getDeviceRev(&talDevice, &rev);
    TALISE_getArmVersion_v2(&talDevice, &arm);
    TALISE_getApiVersion(&talDevice, &api[0], &api[1], &api[2], &api[3]);
    r->arm_version = ((uint32_t)arm.majorVer << 16) | ((uint32_t)arm.minorVer << 8) | arm.rcVer;
    r->api_version = ((api[0] & 0xFF) << 24) | ((api[1] & 0xFF) << 16) | ((api[2] & 0xFF) << 8) | (api[3] & 0xFF);
    LOG("    silicon rev 0x%02x, ARM %u.%u.%u, API %u.%u.%u.%u\r\n", rev, arm.majorVer, arm.minorVer, arm.rcVer,
        (unsigned)api[0], (unsigned)api[1], (unsigned)api[2], (unsigned)api[3]);
    r->arm_up = 1;
    return 0;
}

static int rt_rf_pll(void *c, uint64_t hz)
{
    kc705_radio_talise_t *r = R(c);
    int was, e;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (hz < LO_MIN_HZ || hz > LO_MAX_HZ) return -(int)KC705_RPC_ST_BAD_ARG;
    LOG("[4] RF PLL %u kHz\r\n", (unsigned)(hz / 1000u));
    was = radio_pause(r);
    TAL(TALISE_setRfPllFrequency(&talDevice, TAL_RF_PLL, hz));
    wait_ms(r, 200);
    e = pll_wait(r, 0x07, 300); /* CLK, RF and AUX (the ARM sets the AUX PLL up) */
    if (!e) r->lo_hz[KC705_LO_RF_PLL] = hz;
    if (!e && r->cfg.orx_enable) {
        const taliseOrxLoCfg_t cfg = {.disableAuxPllRelocking = 1, .gpioSelect = TAL_GPIO_INVALID};
        TAL(TALISE_setOrxLoCfg(&talDevice, &cfg));
        TAL(TALISE_setRfPllFrequency(&talDevice, TAL_AUX_PLL, r->lo_hz[KC705_LO_AUX_LO]));
        e = pll_wait(r, 0x04, 500);

    }
    if (!e) e = radio_resume(r, was);
    return e;
}

static int rt_init_cals(void *c, uint32_t mask)
{
    kc705_radio_talise_t *r = R(c);
    uint8_t running = 1, err = 0, ecal = 0, ecode = 0;
    uint32_t since = 0, last = 0, min = 0, a, t, t0;
    int was, e = 0;

    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    was = radio_pause(r);
    LOG("[5] init cals 0x%05x\r\n", (unsigned)mask);
    tx_orx_mapping(&r->cfg);
    r->init_cals_req = mask;
    r->init_cals_err = 0;
    r->cal_aborted = 0;
    t0 = ticks();
    a = TALISE_runInitCals(&talDevice, mask);
    if (a != TALACT_NO_ACTION) return tal_fail("TALISE_runInitCals", a);
    for (t = 0; running && t < INIT_CAL_TIMEOUT_MS; t++) {
        a = TALISE_checkInitCalComplete(&talDevice, &running, &err);
        if (a != TALACT_NO_ACTION) return tal_fail("TALISE_checkInitCalComplete", a);
        if (running) {
            /* The API has returned. A mailbox abort can use SPI during this wait. */
            r->cal_abort_safe = 1;
            wait_ms(r, 1);
            r->cal_abort_safe = 0;
            if (r->cal_aborted) {
                r->init_cals_err = mask & ~r->cal_aborted_mask;
                return -(int)KC705_RPC_ST_DENIED;
            }
        }
    }
    if (running) {
        uint32_t done = 0;
        TALISE_abortInitCals(&talDevice, &done);
        LOG("  [FAIL] init cals timed out after %u ms (completed 0x%05x)\r\n", (unsigned)INIT_CAL_TIMEOUT_MS, (unsigned)done);
        r->init_cals_err = mask & ~done;
        return RT_E_CAL_TIMEOUT;
    }
    TALISE_getInitCalStatus(&talDevice, &since, &last, &min, &ecal, &ecode);
    if (err || ecode) r->init_cals_err = (mask & ~last) ? (mask & ~last) : mask;
    if (!r->linked && !r->init_cals_err) {
        r->retune_cal_mask = mask;
        r->calibrated_lo_hz[0] = r->lo_hz[0];
        r->calibrated_lo_hz[1] = r->lo_hz[1];
    }
    LOG("    %s, %u ms; last run 0x%05x, since power-up 0x%05x, err flag %u cal %u code %u\r\n",
        (err || ecode) ? "ERROR" : "done", (unsigned)((ticks() - t0) / (1000u * TICKS_PER_US)), (unsigned)last,
        (unsigned)since, err, ecal, ecode);
    /* like jesd-bringup: a cal error is reported (CAL_STATUS error mask) but the bring-up continues */
    e = radio_resume(r, was);
    return e;
}

static int rt_jesd_link(void *c)
{
    kc705_radio_talise_t *r = R(c);
    int n = 0;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    LOG("[6] JESD links: framer B (ORx), deframer A (Tx), SYSREF\r\n");
    r->linked = 0;
    jesd_enable(ORX_JESD_BASE, 0);
    TALISE_enableSysrefToFramer(&talDevice, TAL_FRAMER_B, 0);
    TAL(TALISE_enableFramerLink(&talDevice, TAL_FRAMER_B, 0));
    TAL(TALISE_enableFramerLink(&talDevice, TAL_FRAMER_B, 1));
    TAL(TALISE_enableSysrefToFramer(&talDevice, TAL_FRAMER_B, 1));
    jesd_enable(ORX_JESD_BASE, 1);
    /* 1 in ~5 starts the deframer reports FS lost while the FPGA waits for SYNC~: redo the Tx link */
    while (tx_link_start(r, n) && n < TX_LINK_RETRIES) n++;
    r->tx_link_retries = (uint32_t)n;
    wait_ms(r, 20);
    reg_wr(PANEL_BASE + PANEL_ERRORS, 0); /* the (re)link latched TXJ / ORJ on the front panel */
    return 0;                             /* LINK_CHECK decides */
}

static int rt_link_check(void *c)
{
    kc705_radio_talise_t *r = R(c);
    uint16_t d = 0;
    uint8_t f = 0;
    int tx_ok = tx_link_ok(&d), orx_ok = orx_link_ok();
    TALISE_readFramerStatus(&talDevice, TAL_FRAMER_B, &f);
    LOG("[7] Tx link %s (FPGA 0x%02x, deframer 0x%04x), ORx link %s (FPGA 0x%02x, framer 0x%02x)\r\n",
        tx_ok ? "DATA" : "DOWN", (unsigned)jesd_link_state(TX_JESD_BASE), d, orx_ok ? "DATA" : "DOWN",
        (unsigned)jesd_link_state(ORX_JESD_BASE), f);
    r->linked = 0;
    if (!tx_ok) return RT_E_TXLINK;
    if (!orx_ok) return RT_E_ORXLINK;
    r->linked = 1;
    return 0;
}

/* tracking cals the current channel setup can run */
static uint32_t track_allowed(const kc705_radio_cfg_t *c)
{
    uint32_t m = 0;
    if (!c->orx_enable) return 0; /* Tx tracking cals observe the Tx through the ORx */
    m |= c->orx_input == KC705_ORX2 ? KC705_TRACK_ORX2_QEC : KC705_TRACK_ORX1_QEC;
    /* The Tx tracking cals need the Tx observed through the ORx. On this card ORx1 is the Tx loop (20 dB pad),
     * ORx2 is an antenna input: with ORx2 selected they are not run. The user's mask is kept, so switching back
     * to ORx1 brings them back (track_allowed is evaluated again at the TRACK_CALS step / on every set). */
    if (c->orx_input == KC705_ORX2) return m;
    if (c->tx_mask & 1u) m |= KC705_TRACK_TX1_LOL | KC705_TRACK_TX1_QEC;
    if (c->tx_mask & 2u) m |= KC705_TRACK_TX2_LOL | KC705_TRACK_TX2_QEC;
    return m;
}

static int rt_track_cals(void *c, uint32_t mask)
{
    kc705_radio_talise_t *r = R(c);
    uint32_t want = mask & track_allowed(&r->cfg), en = 0;
    uint32_t a;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    radio_pause(r);
    a = TALISE_enableTrackingCals(&talDevice, want);
    if (a != TALACT_NO_ACTION) return tal_fail("TALISE_enableTrackingCals", a);
    TALISE_getEnabledTrackingCals(&talDevice, &en);
    r->track_mask = en;
    TALISE_setDigDcOffsetEn(&talDevice, r->dc_offset_mask); /* 0 = as in the verified jesd-bringup sequence */
    LOG("[8] tracking cals requested 0x%02x, enabled 0x%02x; radio on\r\n", (unsigned)mask, (unsigned)en);
    return radio_on(r);
}

static int rt_reset(void *c)
{
    kc705_radio_talise_t *r = R(c);
    if (r->talise_up) radio_pause(r);
    jesd_enable(TX_JESD_BASE, 0);
    jesd_enable(ORX_JESD_BASE, 0);
    gpio_set(G_ADRV9008_RESETB, 0); /* hold the ADRV9008 in reset */
    r->talise_up = r->arm_up = r->linked = r->radio_on = 0;
    r->chip_info_valid = 0;
    r->mcs_valid = 0;
    r->track_mask = 0;
    return 0;
}

/* ---- runtime ------------------------------------------------------------------------------------- */

static int rt_set_lo(void *c, uint32_t which, uint64_t hz)
{
    kc705_radio_talise_t *r = R(c);
    int was, e;
    uint32_t a;
    if (which > KC705_LO_AUX_LO || hz < LO_MIN_HZ || hz > LO_MAX_HZ) return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    was = radio_pause(r); /* TALISE_setRfPllFrequency needs the radio off */
    a = TALISE_setRfPllFrequency(&talDevice, which == KC705_LO_AUX_LO ? TAL_AUX_PLL : TAL_RF_PLL, hz);
    if (a != TALACT_NO_ACTION) {
        radio_resume(r, was);
        return tal_fail("TALISE_setRfPllFrequency", a);
    }
    e = pll_wait(r, which == KC705_LO_AUX_LO ? 0x04 : 0x02, 500);
    if (!e) r->lo_hz[which] = hz;
    if (radio_resume(r, was) && !e) e = RT_E_PLL;
    return e;
}

static int rt_get_lo(void *c, uint32_t which, uint64_t *hz)
{
    kc705_radio_talise_t *r = R(c);
    if (which > KC705_LO_AUX_LO) return -(int)KC705_RPC_ST_BAD_ARG;
    *hz = r->lo_hz[which];
    if (r->arm_up) {
        uint64_t v = 0;
        if (TALISE_getRfPllFrequency(&talDevice, which == KC705_LO_AUX_LO ? TAL_AUX_PLL : TAL_RF_PLL, &v) == TALACT_NO_ACTION)
            *hz = v;
    }
    return 0;
}

static int rt_lo_retune(kc705_radio_talise_t *r, uint32_t which, uint64_t hz, uint32_t flags)
{
    if (which > KC705_LO_AUX_LO || hz < LO_MIN_HZ || hz > LO_MAX_HZ || flags > 3)
        return -(int)KC705_RPC_ST_BAD_ARG;
    const uint64_t last = r->calibrated_lo_hz[which];
    const uint64_t delta = hz > last ? hz - last : last - hz;
    const uint32_t orx_cals = KC705_TAL_ORX_QEC_INIT;
    const uint32_t tx_cals = KC705_TAL_TX_LO_LEAKAGE_INTERNAL | KC705_TAL_TX_QEC_INIT |
                             KC705_TAL_LOOPBACK_RX_LO_DELAY | KC705_TAL_LOOPBACK_RX_RX_QEC_INIT;
    uint32_t mask = 0;
    if (which == KC705_LO_RF_PLL && r->cfg.tx_mask) mask |= tx_cals;
    if (r->cfg.orx_enable && r->cfg.orx_lo == which) mask |= orx_cals;
    mask &= r->retune_cal_mask;
    if ((flags & 1u) || ((flags & 2u) && delta > 100000000u)) {
        if (!mask) return -(int)KC705_RPC_ST_NOT_SUPPORTED;
        if (reg_rd(REG_WINDOW + KC705_TX_CTRL) & KC705_TX_CTRL_ENABLE_MASK)
            return -(int)KC705_RPC_ST_BUSY;
    } else {
        return rt_set_lo(r, which, hz);
    }

    uint64_t before = 0;
    int rc = rt_get_lo(r, which, &before);
    if (rc) return rc;
    const int was = r->radio_on;
    if (was) {
        TAL(TALISE_radioOff(&talDevice));
        r->radio_on = 0;
    }
    rc = rt_set_lo(r, which, hz);
    if (!rc) {
        rc = rt_init_cals(r, mask);
        if (!rc && r->init_cals_err) rc = RT_E_CAL_TIMEOUT;
    }
    if (rc) {
        const int rollback = rt_set_lo(r, which, before);
        r->calibrated_lo_hz[which] = 0;
        if (rollback) return rollback;
    } else {
        r->calibrated_lo_hz[which] = hz;
    }
    const int resume = radio_resume(r, was);
    return rc ? rc : resume;
}

static int rt_orx_lo_set(kc705_radio_talise_t *r, uint32_t source)
{
    if (source > KC705_LO_AUX_LO) return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->linked || !r->cfg.orx_enable) return -(int)KC705_RPC_ST_NOT_READY;
    if (source == r->cfg.orx_lo) return 0;
    const int rc_lock = pll_wait(r, source == KC705_LO_AUX_LO ? 0x04 : 0x02, 500);
    if (rc_lock) return rc_lock;
    const int was = r->radio_on;
    if (was) {
        TAL(TALISE_radioOff(&talDevice));
        r->radio_on = 0;
    }
    const uint32_t previous = r->cfg.orx_lo;
    r->cfg.orx_lo = source;
    const int rc = radio_resume(r, was);
    if (!rc) return 0;
    r->cfg.orx_lo = previous;
    const int restore = radio_resume(r, was);
    return restore ? restore : rc;
}

static uint32_t rt_lo_locked(void *c)
{
    uint8_t pll = 0;
    if (!R(c)->talise_up || TALISE_getPllsLockStatus(&talDevice, &pll) != TALACT_NO_ACTION) return 0;
    return ((pll & 2) ? 1u << KC705_LO_RF_PLL : 0u) | ((pll & 4) ? 1u << KC705_LO_AUX_LO : 0u);
}

static int configure_atten_pins(uint32_t mode, uint32_t step)
{
    if (mode) drive_gpio(G_TX_ATTEN_PINS, 0);
    for (unsigned ch = 0; ch < 2; ++ch) {
        taliseTxAttenCtrlPin_t pins = {
            .stepSize = (uint8_t)(step / 50u),
            .txAttenIncPin = ch ? TAL_GPIO_06 : TAL_GPIO_04,
            .txAttenDecPin = ch ? TAL_GPIO_07 : TAL_GPIO_05,
            .enable = (uint8_t)mode,
        };
        TAL(TALISE_setTxAttenCtrlPin(&talDevice, ch ? TAL_TX2 : TAL_TX1, &pins));
    }
    return 0;
}

static int rt_set_tx_atten(void *c, uint32_t ch, uint32_t mdb)
{
    kc705_radio_talise_t *r = R(c);
    if (ch > 1 || mdb > TX_ATTEN_MAX_MDB) return -(int)KC705_RPC_ST_BAD_ARG;
    if (r->nco_active) return -(int)KC705_RPC_ST_BUSY;
    mdb = mdb / TX_ATTEN_STEP_MDB * TX_ATTEN_STEP_MDB;
    if (r->atten_gpio) {
        if (!r->radio_on) return -(int)KC705_RPC_ST_NOT_READY;
        uint16_t current;
        const taliseTxChannels_t tx = ch ? TAL_TX2 : TAL_TX1;
        TAL(TALISE_getTxAttenuation(&talDevice, tx, &current));
        const int32_t delta = (int32_t)mdb - current;
        const uint32_t step = r->atten_step_mdb;
        const unsigned distance = (unsigned)(delta < 0 ? -delta : delta);
        if (distance % step) return -(int)KC705_RPC_ST_RANGE;
        const uint32_t pin = 1u << (14 - ch * 2 - (delta < 0));
        for (unsigned count = 0; count < distance / step; ++count) {
            gpio_set(pin, pin);
            delay_us(20);
            gpio_set(pin, 0);
            delay_us(20);
        }
        TAL(TALISE_getTxAttenuation(&talDevice, tx, &current));
        r->tx_atten_mdb[ch] = current;
        return current == mdb ? 0 : RT_E_PLL;
    }
    r->tx_atten_mdb[ch] = (uint16_t)mdb;
    if (r->arm_up) TAL(TALISE_setTxAttenuation(&talDevice, ch ? TAL_TX2 : TAL_TX1, (uint16_t)mdb));
    return 0;
}

static int rt_get_tx_atten(void *c, uint32_t ch, uint32_t *mdb)
{
    kc705_radio_talise_t *r = R(c);
    uint16_t v = 0;
    if (ch > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    *mdb = r->tx_atten_mdb[ch];
    if (r->arm_up && TALISE_getTxAttenuation(&talDevice, ch ? TAL_TX2 : TAL_TX1, &v) == TALACT_NO_ACTION) *mdb = v;
    return 0;
}

static int rt_orx_select(void *c, uint32_t in)
{
    kc705_radio_talise_t *r = R(c);
    if (in > KC705_ORX2) return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->linked) return -(int)KC705_RPC_ST_NOT_READY;
    if (r->profiles[0].orx_bw_hz > KC705_ORX_LIVE_SWITCH_MAX_BW_HZ) return -(int)KC705_RPC_ST_NOT_SUPPORTED;
    r->cfg.orx_input = in;
    if (r->radio_on) {
        TAL(TALISE_setObsRxManualGain(&talDevice, orx_channel(in), r->orx_gain[in]));
        TAL(TALISE_setRxTxEnable(&talDevice, orx_enable_bits(&r->cfg), tx_channels(r->cfg.tx_mask)));
        return apply_orx_lo(r);
    }
    return 0;
}

static int rt_set_orx_gain(void *c, uint32_t ch, uint32_t idx)
{
    kc705_radio_talise_t *r = R(c);
    if (ch > 1 || idx < orx_gain_min() || idx > orx_gain_max()) return -(int)KC705_RPC_ST_BAD_ARG;
    r->orx_gain[ch] = (uint8_t)idx;
    /* only the active input has a gain in the device; the other one is applied when it is selected */
    if (r->arm_up && r->cfg.orx_enable && ch == r->cfg.orx_input)
        TAL(TALISE_setObsRxManualGain(&talDevice, orx_channel(ch), (uint8_t)idx));
    return 0;
}

/* nominal gain relative to the maximum index: 0.5 dB per index in the default ORx gain table */
static int32_t orx_gain_mdb(uint32_t idx) { return -(int32_t)(orx_gain_max() - idx) * 500; }

static int rt_get_orx_gain(void *c, uint32_t ch, uint32_t *idx, int32_t *mdb)
{
    kc705_radio_talise_t *r = R(c);
    uint8_t v = 0;
    if (ch > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    *idx = r->orx_gain[ch];
    if (r->arm_up && r->cfg.orx_enable && ch == r->cfg.orx_input &&
        TALISE_getObsRxGain(&talDevice, orx_channel(ch), &v) == TALACT_NO_ACTION)
        *idx = v;
    *mdb = orx_gain_mdb(*idx);
    return 0;
}

static int rt_load_gain_table(void *c, const char *name)
{
    (void)c;
    if (!strcmp(name, "default")) return 0;
    return -(int)KC705_RPC_ST_NOT_SUPPORTED; /* custom tables: TALISE_programOrxGainTable, not wired yet */
}

static void rt_get_ranges(void *c, kc705_ranges_t *g)
{
    (void)c;
    g->tx_atten_min_mdb = 0;
    g->tx_atten_max_mdb = TX_ATTEN_MAX_MDB;
    g->tx_atten_step_mdb = TX_ATTEN_STEP_MDB;
    g->orx_index_min = orx_gain_min();
    g->orx_index_max = orx_gain_max();
    g->orx_gain_min_mdb = orx_gain_mdb(orx_gain_min());
    g->orx_gain_max_mdb = 0;
    g->lo_min_hz = LO_MIN_HZ;
    g->lo_max_hz = LO_MAX_HZ;
}

static int rt_cal_status(void *c, uint32_t *done, uint32_t *err)
{
    kc705_radio_talise_t *r = R(c);
    uint32_t since = 0, last = 0, min = 0;
    uint8_t ecal = 0, ecode = 0;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    TAL(TALISE_getInitCalStatus(&talDevice, &since, &last, &min, &ecal, &ecode));
    *done = since;
    *err = r->init_cals_err;
    return 0;
}

/* out: FPGA Tx state (3 = DATA with SYNC~ high), FPGA ORx state (3 = DATA), ADRV9008 deframer A status,
 * ADRV9008 framer B status, lanes in use (bits 3:0 Tx lanes, bits 5:4 ORx lanes) */
static int rt_jesd_status(void *c, uint32_t out[5])
{
    uint32_t tx = jesd_link_state(TX_JESD_BASE), rx = jesd_link_state(ORX_JESD_BASE);
    uint16_t d = 0;
    uint8_t f = 0;
    out[0] = ((tx & 3) == 3 && !(tx & 0x10)) ? 2u : (tx & 3);
    out[1] = rx & 3;
    if (R(c)->talise_up) {
        TALISE_readDeframerStatus(&talDevice, TAL_DEFRAMER_A, &d);
        TALISE_readFramerStatus(&talDevice, TAL_FRAMER_B, &f);
    }
    out[2] = d;
    out[3] = f;
    out[4] = 0x3Fu;
    return 0;
}

/* ADI AXI ADXCVR byte offsets and 7-series GTX DRP error counter. */
enum {
    XCVR_DRP_SELECT = 0x60, XCVR_DRP_CONTROL = 0x64, XCVR_DRP_STATUS = 0x68,
    XCVR_TX_DIFF = 0xc0, XCVR_TX_POST = 0xc4, XCVR_TX_PRE = 0xc8,
    XCVR_PRBS_CONTROL = 0x180, XCVR_PRBS_STATUS = 0x184, GTX_RX_PRBS_ERR_CNT = 0x15c,
    XCVR_PRBS_RESET = 1u << 8, XCVR_DRP_BUSY = 1u << 16,
};

static int xcvr_drp(kc705_radio_talise_t *r, uint32_t base, uint32_t lane,
                    uint32_t address, uint32_t *value, int write)
{
    reg_wr(base + XCVR_DRP_SELECT, lane);
    reg_wr(base + XCVR_DRP_CONTROL, (address << 16) | (write ? (1u << 28) | (*value & 0xffffu) : 0));
    for (unsigned ms = 0; ms < 10; ++ms) {
        const uint32_t status = reg_rd(base + XCVR_DRP_STATUS);
        if (!(status & XCVR_DRP_BUSY)) {
            if (!write) *value = status & 0xffffu;
            return 0;
        }
        wait_ms(r, 1);
    }
    return -(int)KC705_RPC_ST_TIMEOUT;
}

static int rt_jesd_prbs(void *c, uint32_t dir, uint32_t order, uint32_t ms, uint32_t errs[4])
{
    kc705_radio_talise_t *r = R(c);
    if (dir > 1 || (order != 7 && order != 15 && order != 31) || ms < 1 || ms > 10000)
        return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->linked) return -(int)KC705_RPC_ST_NOT_READY;
    if ((reg_rd(REG_WINDOW + KC705_TX_CTRL) & KC705_TX_CTRL_ENABLE_MASK) ||
        (reg_rd(REG_WINDOW + KC705_ORX_CTRL) & (KC705_ORX_CTRL_ENABLE_MASK | KC705_ORX_CTRL_TIMED_MASK)))
        return -(int)KC705_RPC_ST_BUSY;
    const uint32_t gtx_pattern = order == 7 ? 1 : order == 15 ? 2 : 4;
    const taliseDeframerPrbsOrder_t tx_pattern = order == 7 ? TAL_PRBS7 : order == 15 ? TAL_PRBS15 : TAL_PRBS31;
    const taliseFramerDataSource_t orx_pattern = order == 7 ? TAL_FTD_PRBS7 : order == 15 ? TAL_FTD_PRBS15 : TAL_FTD_PRBS31;
    const uint32_t base = dir ? ORX_XCVR_BASE : TX_XCVR_BASE;
    const uint32_t prior = reg_rd(base + XCVR_PRBS_CONTROL);
    uint32_t a;
    int rc = 0;
    memset(errs, 0, 4 * sizeof *errs);
    if (dir) {
        a = TALISE_enableFramerTestData(&talDevice, TAL_FRAMER_B, orx_pattern, TAL_FTD_SERIALIZER);
        if (a == TALACT_NO_ACTION) {
            reg_wr(base + XCVR_PRBS_CONTROL, gtx_pattern);
            wait_ms(r, 10); /* allow the receiver to acquire before clearing errors */
            reg_wr(base + XCVR_PRBS_CONTROL, gtx_pattern | XCVR_PRBS_RESET);
            wait_ms(r, 1);
            reg_wr(base + XCVR_PRBS_CONTROL, gtx_pattern);
            wait_ms(r, ms);
            for (unsigned lane = 0; lane < 2 && !rc; ++lane)
                rc = xcvr_drp(r, base, lane, GTX_RX_PRBS_ERR_CNT, &errs[lane], 0);
        } else rc = tal_fail("Framer PRBS setup", a);
        a = TALISE_enableFramerTestData(&talDevice, TAL_FRAMER_B, TAL_FTD_ADC_DATA, TAL_FTD_FRAMERINPUT);
    } else {
        reg_wr(base + XCVR_PRBS_CONTROL, gtx_pattern);
        wait_ms(r, 1);
        a = TALISE_enableDeframerPrbsChecker(&talDevice, tx_pattern, TAL_PRBSCHECK_LANEDATA);
        if (a == TALACT_NO_ACTION) {
            wait_ms(r, 10);
            a = TALISE_clearDeframerPrbsCounters(&talDevice);
        }
        if (a == TALACT_NO_ACTION) {
            wait_ms(r, ms);
            for (unsigned lane = 0; lane < 4; ++lane) {
                uint8_t count, inverted;
                a = TALISE_readDeframerPrbsCounters(&talDevice, lane, &count, &inverted);
                if (a != TALACT_NO_ACTION) break;
                errs[lane] = count;
            }
        }
        if (a != TALACT_NO_ACTION) rc = tal_fail("Deframer PRBS check", a);
        a = TALISE_enableDeframerPrbsChecker(&talDevice, TAL_PRBS_DISABLE, TAL_PRBSCHECK_LANEDATA);
    }
    reg_wr(base + XCVR_PRBS_CONTROL, prior);
    if (a != TALACT_NO_ACTION && !rc) rc = tal_fail("Restore JESD data", a);
    int link = rt_jesd_link(c);
    if (!link) link = rt_link_check(c);
    return link ? link : rc;
}

/* 7-series GTX eye monitor accessed through channel DRP. The ADXCVR
 * eye DMA master is unconnected in this image. Offsets are GTX codes. */
enum { EYE_V = 0x03b, EYE_H = 0x03c, EYE_CTL = 0x03d,
       EYE_ERR = 0x14f, EYE_SAMPLE = 0x150, EYE_STATE = 0x151 };

static int eye_write(kc705_radio_talise_t *r, uint32_t lane, uint32_t reg, uint32_t value)
{
    return xcvr_drp(r, ORX_XCVR_BASE, lane, reg, &value, 1);
}

static int eye_read(kc705_radio_talise_t *r, uint32_t lane, uint32_t reg, uint32_t *value)
{
    return xcvr_drp(r, ORX_XCVR_BASE, lane, reg, value, 0);
}

static int eye_measure(kc705_radio_talise_t *r, uint32_t lane, uint32_t control,
                       uint32_t *samples, uint32_t *errors)
{
    int rc = eye_write(r, lane, EYE_CTL, control | 1);
    uint32_t status = 0;
    for (unsigned ms = 0; ms < 50 && !rc; ++ms) {
        rc = eye_read(r, lane, EYE_STATE, &status);
        if ((status & 0xf) == 5) break;
        wait_ms(r, 1);
    }
    const int stop = eye_write(r, lane, EYE_CTL, control);
    if (!rc) rc = stop;
    if (!rc && (status & 0xf) != 5) rc = -(int)KC705_RPC_ST_TIMEOUT;
    if (!rc) rc = eye_read(r, lane, EYE_SAMPLE, samples);
    if (!rc) rc = eye_read(r, lane, EYE_ERR, errors);
    return rc;
}

static int rt_xcvr_eyescan(void *c, uint32_t dir, uint32_t lane)
{
    kc705_radio_talise_t *r = R(c);
    if (dir != 1 || lane > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->linked) return -(int)KC705_RPC_ST_NOT_READY;
    if (reg_rd(REG_WINDOW + KC705_ORX_CTRL) & (KC705_ORX_CTRL_ENABLE_MASK | KC705_ORX_CTRL_TIMED_MASK))
        return -(int)KC705_RPC_ST_BUSY;
    r->eye_valid = 0;
    uint32_t hsave, vsave, ctl;
    int rc = eye_read(r, lane, EYE_H, &hsave);
    if (!rc) rc = eye_read(r, lane, EYE_V, &vsave);
    if (!rc) rc = eye_read(r, lane, EYE_CTL, &ctl);
    if (rc) return rc;
    if (ctl & 0x3f) return -(int)KC705_RPC_ST_BUSY;
    const uint32_t control = ctl | 0x300u;
    const unsigned ut_count = reg_rd(ORX_XCVR_BASE + 0x20u) & (1u << 12) ? 1 : 2;
    for (unsigned y = 0; y < 9 && !rc; ++y) {
        const int v = 64 - (int)y * 16;
        const uint32_t vcode = v < 0 ? 0x80u | (uint32_t)-v : (uint32_t)v;
        for (unsigned x = 0; x < 9 && !rc; ++x) {
            const int h = (int)x * 8 - 32;
            rc = eye_write(r, lane, EYE_H, (hsave & 0xf000) | ((uint32_t)h & 0xfff));
            uint32_t samples = 0, errors = 0;
            for (unsigned ut = 0; ut < ut_count && !rc; ++ut) {
                uint32_t sc = 0, ec = 0;
                rc = eye_write(r, lane, EYE_V, (vsave & 0x600) | (4u << 11) | (ut << 8) | vcode);
                if (!rc) rc = eye_measure(r, lane, control, &sc, &ec);
                samples += sc;
                errors += ec;
            }
            const unsigned pos = 2 * (y * 9 + x);
            r->eye[pos] = samples;
            r->eye[pos + 1] = errors;
        }
    }
    const int ct = eye_write(r, lane, EYE_CTL, ctl);
    const int vt = eye_write(r, lane, EYE_V, vsave);
    const int ht = eye_write(r, lane, EYE_H, hsave);
    if (!rc) rc = ct ? ct : vt ? vt : ht;
    if (!rc) {
        r->eye_valid = 1;
        r->eye_lane = (uint8_t)lane;
    }
    return rc;
}

static int rt_temperature(void *c, int32_t *mdegc)
{
    int16_t t = 0;
    if (!R(c)->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    TAL(TALISE_getTemperature(&talDevice, &t));
    *mdegc = (int32_t)t * 1000;
    return 0;
}

#define USER_GPIO (G_TX1_EN | G_TX2_EN | G_ORX1_EN | G_ORX2_EN | G_ORX_TDD_SEL | G_ADRV9008_TEST)

/* mask / value: bits of gpio[63:32]; only the radio enable / TDD select / test pins can be set */
static int rt_gpio_set(void *c, uint32_t mask, uint32_t value)
{
    (void)c;
    if (mask & ~USER_GPIO) return -(int)KC705_RPC_ST_BAD_ARG;
    gpio_set(mask, value);
    return 0;
}

/* pin-mode enables (TX1/TX2_ENABLE, RX1/RX2_ENABLE as ORx1/ORx2); the radio runs in SPI mode, where the
 * ADRV9008 ignores them */
static int rt_tdd_pins(void *c, uint32_t pa, uint32_t lna)
{
    uint32_t v = ((pa & 1u) ? G_TX1_EN : 0u) | ((pa & 2u) ? G_TX2_EN : 0u) | ((lna & 1u) ? G_ORX1_EN : 0u) |
                 ((lna & 2u) ? G_ORX2_EN : 0u);
    (void)c;
    gpio_set(G_TX1_EN | G_TX2_EN | G_ORX1_EN | G_ORX2_EN, v);
    return 0;
}

static int rt_clk_status(void *c, uint32_t *src, uint32_t *locked)
{
    uint32_t rb = 0;
    *src = KC705_CLK_INTERNAL;
    *locked = 0;
    if (R(c)->clocks_up && !ad9528_readback(&rb) && (rb & AD9528_RB_PLL2_LOCKED)) *locked |= 1u;
    if (kc705_si5324_locked()) *locked |= 2u;
    return 0;
}

static int rt_clk_select(void *c, uint32_t src)
{
    (void)c;
    if (src == KC705_CLK_INTERNAL) return 0;
    return -(int)KC705_RPC_ST_NOT_SUPPORTED; /* AD9528 runs from its VCXO; no REFA wired up */
}

static unsigned rt_profile_count(void *c) { return R(c)->num_profiles; }
static const kc705_profile_t *rt_profile_get(void *c, unsigned i)
{
    (void)i;
    return &R(c)->profiles[0];
}

static void rt_version(void *c, uint32_t *api, uint32_t *arm, uint32_t *stream)
{
    *api = R(c)->api_version;
    *arm = R(c)->arm_version;
    *stream = 0;
}

static int rt_track_cal_status(void *c, uint32_t cal, uint32_t out[6])
{
    kc705_radio_talise_t *r = R(c);
    uint32_t pend = 0, a = TALACT_NO_ACTION;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (!cal || (cal & (cal - 1)) || !(cal & KC705_TRACK_ALL)) return -(int)KC705_RPC_ST_BAD_ARG;
    memset(out, 0, 6 * sizeof(uint32_t));
    if (cal == KC705_TRACK_ORX1_QEC || cal == KC705_TRACK_ORX2_QEC) {
        taliseOrxQecStatus_t s;
        memset(&s, 0, sizeof(s));
        a = TALISE_getOrxQecStatus(&talDevice, cal == KC705_TRACK_ORX1_QEC ? TAL_ORX1 : TAL_ORX2, &s);
        out[0] = s.errorCode; out[1] = s.percentComplete; out[2] = s.selfcheckIrrDb;
        out[3] = s.iterCount; out[4] = s.updateCount;
    } else if (cal == KC705_TRACK_TX1_LOL || cal == KC705_TRACK_TX2_LOL) {
        taliseTxLolStatus_t s;
        memset(&s, 0, sizeof(s));
        a = TALISE_getTxLolStatus(&talDevice, cal == KC705_TRACK_TX1_LOL ? TAL_TX1 : TAL_TX2, &s);
        out[0] = s.errorCode; out[1] = s.percentComplete; out[2] = s.varianceMetric;
        out[3] = s.iterCount; out[4] = s.updateCount;
    } else {
        taliseTxQecStatus_t s;
        memset(&s, 0, sizeof(s));
        a = TALISE_getTxQecStatus(&talDevice, cal == KC705_TRACK_TX1_QEC ? TAL_TX1 : TAL_TX2, &s);
        out[0] = s.errorCode; out[1] = s.percentComplete; out[2] = s.correctionMetric;
        out[3] = s.iterCount; out[4] = s.updateCount;
    }
    if (a != TALACT_NO_ACTION) return tal_fail("tracking cal status", a);
    TALISE_getPendingTrackingCals(&talDevice, &pend);
    out[5] = pend;
    return 0;
}

static int rt_track_window(void *c, uint32_t ms)
{
    kc705_radio_talise_t *r = R(c);
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (!r->cfg.orx_enable) return -(int)KC705_RPC_ST_NOT_SUPPORTED;
    if (!ms || ms > 60000u) return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->radio_on) return -(int)KC705_RPC_ST_NOT_READY;
    TAL(TALISE_setRxTxEnable(&talDevice, TAL_RXOFF_EN, tx_channels(r->cfg.tx_mask)));
    wait_ms(r, ms);
    TAL(TALISE_setRxTxEnable(&talDevice, orx_enable_bits(&r->cfg), tx_channels(r->cfg.tx_mask)));
    return 0;
}

/* ---- test signal sources: TPL DDS (two tones per converter) and the Talise Tx NCO ---------------------- */
static int rt_tx_src(void *c, uint32_t ch, uint32_t source)
{
    (void)c;
    if (ch > 1 || (source != KC705_TX_SRC_DMA && source != KC705_TX_SRC_DDS)) return -(int)KC705_RPC_ST_BAD_ARG;
    tx_source(ch, source);
    return 0;
}

/* dBFS (milli-dB, <= 0) to the TPL DDS scale, 1.1.14 */
static uint32_t dds_scale(int32_t mdbfs)
{
    uint64_t gain = 1u << 30, base = 1073618212u; /* 10^(-0.001/20) in Q30 */
    for (uint32_t e = (uint32_t)-mdbfs; e; e >>= 1) {
        if (e & 1u) gain = (gain * base + (1u << 29)) >> 30;
        base = (base * base + (1u << 29)) >> 30;
    }
    return (uint32_t)((gain + (1u << 15)) >> 16);
}

static int rt_tx_dds(void *c, uint32_t ch, uint32_t tone, int64_t freq, int32_t mdbfs, uint32_t mdeg, uint32_t en)
{
    kc705_radio_talise_t *r = R(c);
    const int64_t fs = r->profiles[0].sample_rate_hz;
    if (ch > 1 || tone > 1 || en > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    if (freq < -fs / 2 || freq >= fs / 2 || mdbfs < -120000 || mdbfs > 0) return -(int)KC705_RPC_ST_BAD_ARG;
    const int64_t inc = (freq * 65536 + (freq < 0 ? -fs / 2 : fs / 2)) / fs;
    const uint32_t phase = (uint32_t)(((uint64_t)(mdeg % 360000u) * 65536 + 180000) / 360000);
    const uint32_t scale = en ? dds_scale(mdbfs) : 0;
    for (unsigned iq = 0; iq < 2; ++iq) {
        /* Q lags I by 90 degrees so that a positive frequency is above the LO (measured on the board) */
        const uint32_t addr = TX_TPL_BASE + 0x400u + 0x40u * (2 * ch + iq) + tone * 8;
        reg_wr(addr, scale);
        reg_wr(addr + 4, ((uint32_t)((phase + iq * 0xC000u) & 0xFFFFu) << 16) | (uint16_t)inc);
    }
    if (en) tx_source(ch, KC705_TX_SRC_DDS);
    reg_wr(TX_TPL_BASE + 0x44u, 1); /* SYNC */
    return 0;
}

static int rt_tx_nco(void *c, uint32_t en, int32_t f1, int32_t f2)
{
    kc705_radio_talise_t *r = R(c);
    const int32_t limit = (int32_t)(r->profiles[0].sample_rate_hz / 2000);
    if (en > 1 || (en && (f1 < -limit || f1 >= limit || f2 < -limit || f2 >= limit))) return -(int)KC705_RPC_ST_BAD_ARG;
    if (en && (reg_rd(REG_WINDOW + KC705_TX_CTRL) & KC705_TX_CTRL_ENABLE_MASK)) return -(int)KC705_RPC_ST_BUSY;
    if (en && r->atten_gpio) return -(int)KC705_RPC_ST_BUSY;
    taliseTxNcoTestToneCfg_t cfg = {.enable = (uint8_t)en, .tx1ToneFreq_kHz = f1, .tx2ToneFreq_kHz = f2};
    TAL(TALISE_enableTxNco(&talDevice, &cfg));
    r->nco_active = cfg.enable;
    if (!en) /* put the programmed attenuation back */
        for (unsigned ch = 0; ch < 2; ++ch)
            TAL(TALISE_setTxAttenuation(&talDevice, ch ? TAL_TX2 : TAL_TX1,
                (r->cfg.tx_mask & (1u << ch)) ? r->tx_atten_mdb[ch] : TX_ATTEN_MAX_MDB));
    return 0;
}

static int rt_channel_enable(kc705_radio_talise_t *r, uint32_t tx_mask, uint32_t orx_enable)
{
    kc705_radio_cfg_t next = r->cfg;
    if (!r->linked) return -(int)KC705_RPC_ST_NOT_READY;
    next.tx_mask = tx_mask;
    next.orx_enable = orx_enable;
    if (r->radio_on) {
        for (unsigned ch = 0; ch < 2; ++ch) {
            if (!r->nco_active && !r->atten_gpio && ((tx_mask ^ r->cfg.tx_mask) & (1u << ch)))
                TAL(TALISE_setTxAttenuation(&talDevice, ch ? TAL_TX2 : TAL_TX1,
                    (tx_mask & (1u << ch)) ? r->tx_atten_mdb[ch] : TX_ATTEN_MAX_MDB));
        }
        if (orx_enable && !r->cfg.orx_enable)
            TAL(TALISE_setObsRxManualGain(&talDevice, orx_channel(next.orx_input), r->orx_gain[next.orx_input]));
        TAL(TALISE_setRxTxEnable(&talDevice, orx_enable_bits(&next), tx_channels(tx_mask)));
    }
    r->cfg = next;
    return r->radio_on ? apply_orx_lo(r) : 0;
}

static int rt_management_rpc(void *ctx, uint16_t op, const uint32_t *a, uint32_t n,
                             uint32_t *reply, uint32_t *nr)
{
    kc705_radio_talise_t *r = R(ctx);
    int rc;
    switch (op) {
    case KC705_OP_CHIP_INFO:
        if (!r->talise_up || !r->chip_info_valid) return -(int)KC705_RPC_ST_NOT_READY;
        reply[0] = r->product_id;
        reply[1] = r->device_rev;
        reply[2] = r->api_version;
        reply[3] = r->arm_version;
        reply[4] = 0;
        *nr = 5;
        return 0;
    case KC705_OP_RADIO_OFF:
        if (r->radio_on) {
            TAL(TALISE_radioOff(&talDevice));
            r->radio_on = 0;
        }
        return 0;
    case KC705_OP_RADIO_ON:
        return r->radio_on ? 0 : radio_on(r);
    case KC705_OP_CHAN_ENABLE_GET:
        reply[0] = 0;
        reply[1] = r->radio_on ? r->cfg.tx_mask : 0;
        reply[2] = r->radio_on && r->cfg.orx_enable ? 1u << r->cfg.orx_input : 0;
        *nr = 3;
        return 0;
    case KC705_OP_TX_ENABLE:
    case KC705_OP_ORX_ENABLE: {
        const int tx = op == KC705_OP_TX_ENABLE;
        if (n != 1 || a[0] > (tx ? 3u : 1u)) return -(int)KC705_RPC_ST_BAD_ARG;
        const uint32_t value = a[0];
        rc = rt_channel_enable(r, tx ? value : r->cfg.tx_mask, tx ? r->cfg.orx_enable : value);
        if (!rc) {
            reply[0] = value;
            *nr = 1;
        }
        return rc;
    }
    case KC705_OP_CAL_ABORT:
        if (!r->cal_abort_safe) return -(int)KC705_RPC_ST_NOT_READY;
        if (!r->cal_aborted) {
            /* A Talise call can poll the mailbox. Do not enter CAL_ABORT again. */
            r->cal_abort_safe = 0;
            TAL(TALISE_abortInitCals(&talDevice, &r->cal_aborted_mask));
            r->cal_aborted = 1;
        }
        reply[0] = r->cal_aborted_mask;
        *nr = 1;
        return 0;
    case KC705_OP_MCS_STATUS:
        if (n != 0) return -(int)KC705_RPC_ST_BAD_ARG;
        if (!r->mcs_valid) return -(int)KC705_RPC_ST_NOT_READY;
        reply[0] = r->mcs_status;
        *nr = 1;
        return 0;
    case KC705_OP_JESD_CFG: {
        const uint32_t values[] = {
            tx_cfg.lanes, tx_cfg.M, tx_cfg.F, tx_cfg.K, 1, tx_cfg.NP,
            orx_cfg.lanes, orx_cfg.M, orx_cfg.F, orx_cfg.K, 1, orx_cfg.NP,
            r->profiles[0].lane_rate_khz,
            talInit.jesd204Settings.deframerA.deserializerLaneCrossbar,
            talInit.jesd204Settings.framerB.serializerLaneCrossbar,
            (uint32_t)(tx_cfg.scramble != 0) | ((uint32_t)(orx_cfg.scramble != 0) << 1),
            talInit.jesd204Settings.deframerA.externalSysref,
        };
        memcpy(reply, values, sizeof(values));
        *nr = sizeof(values) / sizeof(values[0]);
        return 0;
    }
    case KC705_OP_PROFILE_DETAIL: {
        const taliseTxProfile_t *tx = &talInit.tx.txProfile;
        const taliseORxProfile_t *orx = &talInit.obsRx.orxProfile;
        const taliseRxProfile_t *rx = &talInit.rx.rxProfile;
        char profile[32] = "";
        if (n != 0 && n != 8) return -(int)KC705_RPC_ST_BAD_ARG;
        if (n) kc705_rpc_get_str32(a, profile);
        if (profile[0] && strcmp(profile, r->profiles[0].name)) return -(int)KC705_RPC_ST_NOT_FOUND;
        const uint32_t values[] = {
            tx->txFirInterpolation, tx->thb1Interpolation, tx->thb2Interpolation, tx->txInt5Interpolation,
            tx->txFir.numFirCoefs, orx->rxFirDecimation, orx->rxDec5Decimation, orx->rhb1Decimation,
            orx->rxFir.numFirCoefs, rx->rxDdcMode, (uint32_t)rx->rxNcoShifterCfg.bandANco1Freq_kHz,
            (uint32_t)rx->rxNcoShifterCfg.bandANco2Freq_kHz,
        };
        memcpy(reply, values, sizeof(values));
        *nr = sizeof(values) / sizeof(values[0]);
        return 0;
    }
    case KC705_OP_LO_RETUNE:
        if (n != 4) return -(int)KC705_RPC_ST_BAD_ARG;
        return rt_lo_retune(r, a[0], (uint64_t)a[1] | ((uint64_t)a[2] << 32), a[3]);
    case KC705_OP_ORX_LO_SRC_SET:
        if (n != 1) return -(int)KC705_RPC_ST_BAD_ARG;
        return rt_orx_lo_set(r, a[0]);
    case KC705_OP_ORX_LO_SRC_GET: {
        uint64_t hz;
        if (n != 0) return -(int)KC705_RPC_ST_BAD_ARG;
        const int rc = rt_get_lo(r, r->cfg.orx_lo, &hz);
        if (rc) return rc;
        reply[0] = r->cfg.orx_lo;
        reply[1] = (uint32_t)hz;
        reply[2] = (uint32_t)(hz >> 32);
        *nr = 3;
        return 0;
    }
    case KC705_OP_XCVR_EYE_RESULT:
        if (n != 0) return -(int)KC705_RPC_ST_BAD_ARG;
        if (!r->eye_valid) return -(int)KC705_RPC_ST_NOT_READY;
        reply[0] = r->eye_lane;
        reply[1] = reply[2] = 9;
        memcpy(reply + 3, r->eye, sizeof r->eye);
        *nr = 3 + sizeof r->eye / sizeof r->eye[0];
        return 0;
    case KC705_OP_GTX_DRIVE:
        /* ADXCVR shares these Tx controls across all four lanes. */
        if (n != 6 || a[0] != 0 || a[1] != 0xff || a[5] > 1 ||
            (a[5] && (a[2] > 15 || a[3] > 31 || a[4] > 31)))
            return -(int)KC705_RPC_ST_BAD_ARG;
        if (a[5]) {
            if (reg_rd(REG_WINDOW + KC705_TX_CTRL) & KC705_TX_CTRL_ENABLE_MASK)
                return -(int)KC705_RPC_ST_BUSY;
            reg_wr(TX_XCVR_BASE + XCVR_TX_DIFF, a[2]);
            reg_wr(TX_XCVR_BASE + XCVR_TX_POST, a[3]);
            reg_wr(TX_XCVR_BASE + XCVR_TX_PRE, a[4]);
        }
        reply[0] = reg_rd(TX_XCVR_BASE + XCVR_TX_DIFF);
        reply[1] = reg_rd(TX_XCVR_BASE + XCVR_TX_POST);
        reply[2] = reg_rd(TX_XCVR_BASE + XCVR_TX_PRE);
        *nr = 3;
        return 0;
    case KC705_OP_TRACK_BATCH: {
        if (n != 2 || a[0] > 1 || a[1] > 1) return -(int)KC705_RPC_ST_BAD_ARG;
        const int was = r->radio_on;
        if (was) {
            TAL(TALISE_radioOff(&talDevice));
            r->radio_on = 0;
        }
        /* no-OS's getter shifts the high byte by two and leaves the output
         * unset for unknown values. Decode the ARM word as written by its setter. */
        uint8_t bytes[4] = {0};
        uint32_t rc = a[1] ? TALISE_setTrackingCalsBatchSize(&talDevice, (taliseTrackingCalBatchSize_t)a[0]) : TALACT_NO_ACTION;
        if (rc == TALACT_NO_ACTION)
            rc = TALISE_readArmConfig(&talDevice, TALISE_ARM_OBJECTID_CAL_SCHEDULER, 0x3c, bytes, sizeof bytes);
        const int resume = radio_resume(r, was);
        if (rc != TALACT_NO_ACTION) return tal_fail("Tracking batch", rc);
        if (resume) return resume;
        const uint32_t us = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
        if (us != 500 && us != 200) return -(int)KC705_RPC_ST_NOT_SUPPORTED;
        reply[0] = us == 500 ? TAL_TRACK_BATCH_SIZE_500_US : TAL_TRACK_BATCH_SIZE_200_US;
        *nr = 1;
        return 0;
    }
    case KC705_OP_DC_OFFSET_SET:
        if (n != 2 || a[0] != 0 || a[1] < 8 || a[1] > 20) return -(int)KC705_RPC_ST_BAD_ARG;
        TAL(TALISE_setDigDcOffsetMShift(&talDevice, TAL_DC_OFFSET_ORX_CHN, (uint8_t)a[1]));
        return 0;
    case KC705_OP_DC_OFFSET_GET: {
        uint8_t shift;
        if (n != 1 || a[0] != 0) return -(int)KC705_RPC_ST_BAD_ARG;
        TAL(TALISE_getDigDcOffsetMShift(&talDevice, TAL_DC_OFFSET_ORX_CHN, &shift));
        reply[0] = shift;
        *nr = 1;
        return 0;
    }
    case KC705_OP_EXT_LOL_RESET:
        if (n != 1 || a[0] < 1 || a[0] > 2) return -(int)KC705_RPC_ST_BAD_ARG;
        TAL(TALISE_resetExtTxLolChannel(&talDevice, a[0] == 1 ? TAL_TX1 : TAL_TX2));
        return 0;
    case KC705_OP_TX_ATTEN_MODE:
        if (n != 3 || a[0] > 1 || a[2] > 1 ||
            (a[2] && a[1] != 50 && a[1] != 100 && a[1] != 200 && a[1] != 400))
            return -(int)KC705_RPC_ST_BAD_ARG;
        if (a[2]) {
            if (r->nco_active) return -(int)KC705_RPC_ST_BUSY;
            const int rc = configure_atten_pins(a[0], a[1]);
            if (rc) {
                configure_atten_pins(r->atten_gpio, r->atten_step_mdb);
                return rc;
            }
            r->atten_gpio = (uint8_t)a[0];
            r->atten_step_mdb = (uint16_t)a[1];
        }
        reply[0] = r->atten_gpio;
        reply[1] = r->atten_step_mdb;
        *nr = 2;
        return 0;
    case KC705_OP_DAC_FULL_SCALE:
        if (n != 2 || a[0] > 1 || a[1] > 1) return -(int)KC705_RPC_ST_BAD_ARG;
        if (a[1]) r->dac_boost_staged = (uint8_t)a[0];
        reply[0] = r->dac_boost_staged;
        reply[1] = r->dac_boost_applied;
        *nr = 2;
        return 0;
    case KC705_OP_PA_PROT_SET: {
        if (n != 5 || a[0] > 1 || a[1] > 14 || a[2] < 1 || a[2] > 8191 ||
            a[3] > 30 || a[4] > 255 || (a[3] && !a[4])) return -(int)KC705_RPC_ST_BAD_ARG;
        taliseTxPaProtectCfg_t cfg = {
            .avgDuration = (uint8_t)a[1], .tx1PowerThreshold = (uint16_t)a[2],
            .tx2PowerThreshold = (uint16_t)a[2], .peakCount = (uint8_t)a[3],
            .tx1PeakThreshold = (uint8_t)(a[4] ? a[4] : 1), .tx2PeakThreshold = (uint8_t)(a[4] ? a[4] : 1),
        };
        TAL(TALISE_setPaProtectionCfg(&talDevice, &cfg));
        /* ADI disables autonomous attenuation on this silicon. Control
         * only the measurement enable bit and expose the alarm flags. */
        uint8_t reg;
        if (spi_reg_read(0, TALISE_ADDR_PA_PROTECTION_CONFIGURATION, &reg) ||
            spi_reg_write(0, TALISE_ADDR_PA_PROTECTION_CONFIGURATION, (uint8_t)((reg & ~1u) | a[0])))
            return -(int)KC705_RPC_ST_TIMEOUT;
        return 0;
    }
    case KC705_OP_PA_PROT_GET: {
        if (n != 0) return -(int)KC705_RPC_ST_BAD_ARG;
        taliseTxPaProtectCfg_t cfg;
        uint8_t reg, flags;
        TAL(TALISE_getPaProtectionCfg(&talDevice, &cfg));
        TAL(TALISE_getPaProtectErrorFlags(&talDevice, &flags));
        if (spi_reg_read(0, TALISE_ADDR_PA_PROTECTION_CONFIGURATION, &reg))
            return -(int)KC705_RPC_ST_TIMEOUT;
        reply[0] = reg & 1;
        reply[1] = cfg.avgDuration;
        reply[2] = cfg.tx1PowerThreshold;
        reply[3] = cfg.peakCount;
        reply[4] = cfg.tx1PeakThreshold;
        reply[5] = flags;
        *nr = 6;
        return 0;
    }
    case KC705_OP_TX_SAMPLE_POWER: {
        if (n != 0) return -(int)KC705_RPC_ST_BAD_ARG;
        uint8_t reg;
        if (spi_reg_read(0, TALISE_ADDR_PA_PROTECTION_CONFIGURATION, &reg)) return -(int)KC705_RPC_ST_TIMEOUT;
        reply[0] = reg & 1;
        reply[1] = reply[2] = 0;
        if (reg & 1) {
            uint16_t p1 = 0, p2 = 0;
            TAL(TALISE_getTxSamplePower(&talDevice, TAL_TX1, &p1));
            TAL(TALISE_getTxSamplePower(&talDevice, TAL_TX2, &p2));
            reply[1] = p1;
            reply[2] = p2;
        }
        *nr = 3;
        return 0;
    }
    case KC705_OP_AUXADC_READ: {
        if (n != 2 || a[0] > TAL_AUXADC_CH3 || a[1] < 1 || a[1] > 1000)
            return -(int)KC705_RPC_ST_BAD_ARG;
        if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
        taliseAuxAdcConfig_t cfg = {
            .auxAdcChannelSel = (taliseAuxAdcChannels_t)a[0],
            .auxAdcMode = TAL_AUXADC_NONPIN_MODE,
            .numSamples = (uint16_t)a[1],
            .samplingPeriod_us = 100,
        };
        taliseAuxAdcResult_t adc = {0};
        TAL(TALISE_startAuxAdc(&talDevice, &cfg));
        for (unsigned ms = 0; ms < 300; ++ms) {
            delay_ms(1);
            TAL(TALISE_readAuxAdc(&talDevice, &adc));
            if (adc.completeIndicator && adc.numSamples == cfg.numSamples) {
                reply[0] = adc.auxAdcCodeAvg;
                /* Nominal transfer function from ADI UG-1295, without board-level calibration. */
                reply[1] = (3300u * adc.auxAdcCodeAvg + 2047u) / 4095u;
                *nr = 2;
                return 0;
            }
        }
        return -(int)KC705_RPC_ST_TIMEOUT;
    }
    case KC705_OP_FRAMER_TEST: {
        static const taliseFramerDataSource_t patterns[] = {
            TAL_FTD_ADC_DATA, TAL_FTD_PRBS7, TAL_FTD_PRBS15, TAL_FTD_PRBS31, TAL_FTD_RAMP,
        };
        if (n != 2 || a[0] >= sizeof patterns / sizeof patterns[0] || a[1] > 1 ||
            (a[1] && a[0] == 0))
            return -(int)KC705_RPC_ST_BAD_ARG;
        if (!r->linked) return -(int)KC705_RPC_ST_NOT_READY;
        if (reg_rd(REG_WINDOW + KC705_ORX_CTRL) & (KC705_ORX_CTRL_ENABLE_MASK | KC705_ORX_CTRL_TIMED_MASK))
            return -(int)KC705_RPC_ST_BUSY;
        const taliseFramerDataSource_t source = a[1] ? patterns[a[0]] : TAL_FTD_ADC_DATA;
        const taliseFramerInjectPoint_t point = source == TAL_FTD_PRBS7 || source == TAL_FTD_PRBS15 ||
            source == TAL_FTD_PRBS31 ? TAL_FTD_SERIALIZER : TAL_FTD_FRAMERINPUT;
        TAL(TALISE_enableFramerTestData(&talDevice, TAL_FRAMER_B, source, point));
        return 0;
    }
    case KC705_OP_RX_ENABLE:
    case KC705_OP_SET_RX_GAIN:
    case KC705_OP_GET_RX_GAIN:
    case KC705_OP_RX_GAIN_MODE:
    case KC705_OP_AGC_CFG:
    case KC705_OP_RX_DEC_POWER:
    case KC705_OP_RX_HD2_CFG:
    case KC705_OP_RX_DIG_DC:
    case KC705_OP_FRAMER_A_STATUS:
        return -(int)KC705_RPC_ST_NOT_SUPPORTED; /* ADRV9008-2 profile disables Framer A and main Rx */
    default:
        return kc705_board_management_rpc(op, a, n, reply, nr);
    }
}

const kc705_radio_ops_t kc705_radio_talise_ops = {
    rt_clocks_init, rt_talise_init, rt_arm_load, rt_rf_pll, rt_init_cals, rt_jesd_link, rt_link_check,
    rt_track_cals, rt_reset, rt_set_lo, rt_get_lo, rt_lo_locked, rt_set_tx_atten, rt_get_tx_atten,
    rt_orx_select, rt_set_orx_gain, rt_get_orx_gain, rt_load_gain_table, rt_get_ranges, rt_cal_status,
    rt_jesd_status, rt_jesd_prbs, rt_xcvr_eyescan, rt_temperature, rt_gpio_set, rt_tdd_pins, rt_clk_status,
    rt_clk_select, rt_profile_count, rt_profile_get, rt_version, rt_track_cal_status, rt_track_window,
    rt_tx_src, rt_tx_dds, rt_tx_nco,
    .fw_features = KC705_FW_CHIP_INFO | KC705_FW_RADIO_ONOFF | KC705_FW_CHAN_ENABLE |
                   KC705_FW_TX_DDS | KC705_FW_CAL_ABORT | KC705_FW_JESD_CFG |
                   KC705_FW_LO_RETUNE | KC705_FW_ORX_LO_SRC | KC705_FW_GTX_DRIVE | KC705_FW_JESD_PRBS |
                   KC705_FW_DC_OFFSET | KC705_FW_TRACK_BATCH | KC705_FW_EXT_LOL_RESET |
                   KC705_FW_DAC_FULL_SCALE | KC705_FW_PA_MEASURE | KC705_FW_TX_NCO | KC705_FW_ATTEN_MODE | KC705_FW_EYESCAN |
                   KC705_FW_SPI_RAW | KC705_FW_AD9528_RPC | KC705_FW_I2C | KC705_FW_MCS_STATUS | KC705_FW_FRAMER_TEST | KC705_FW_AUXADC | KC705_FW_TX_POWER,
    .time_us = kc705_radio_talise_time_us,
    .management_rpc = rt_management_rpc,
    .clock_apply_begin = kc705_clock_apply_begin,
    .clock_apply_finish = kc705_clock_apply_finish,
};

void kc705_radio_talise_init(kc705_radio_talise_t *r)
{
    kc705_profile_t *p = &r->profiles[0];
    uint32_t fs;
    memset(r, 0, sizeof(*r));
    r->timer_last = ticks();
    /* the one profile the FPGA links support (lane rate 9.8304 Gb/s, dev_clk 245.76 MHz with 2 samples per
     * clock): rates from talInit, name as in the simulator so hosts see the same profile list */
    fs = talInit.tx.txProfile.txInputRate_kHz * 1000u;
    strcpy(p->name, "tx491_orx491");
    p->sample_rate_hz = fs;
    p->orx_rate_hz = talInit.obsRx.orxProfile.orxOutputRate_kHz * 1000u;
    p->rx_rate_hz = talInit.rx.rxProfile.rxOutputRate_kHz * 1000u; /* 0 on the ADRV9008-2 profile (no Rx) */
    p->tx_bw_hz = talInit.tx.txProfile.rfBandwidth_Hz;
    p->orx_bw_hz = talInit.obsRx.orxProfile.rfBandwidth_Hz;
    p->lane_rate_khz = (uint32_t)((uint64_t)fs * 20u / 1000u);
    r->num_profiles = 1;
    r->tx_atten_mdb[0] = r->tx_atten_mdb[1] = TX_ATTEN_DEFAULT_MDB;
    r->orx_gain[0] = r->orx_gain[1] = ORX_GAIN_DEFAULT;
    r->lo_hz[0] = r->lo_hz[1] = 2400000000ull;
}

int kc705_radio_talise_set_dc_offset(kc705_radio_talise_t *r, uint8_t mask)
{
    uint8_t rb = 0;
    r->dc_offset_mask = mask & 0x0Cu;
    if (!r->arm_up) return 0;
    TAL(TALISE_setDigDcOffsetEn(&talDevice, r->dc_offset_mask));
    TALISE_getDigDcOffsetEn(&talDevice, &rb);
    LOG("ORx digital DC offset enable 0x%x (read back 0x%x)\r\n", r->dc_offset_mask, rb);
    return 0;
}

void kc705_radio_talise_print_status(kc705_radio_talise_t *r)
{
    uint32_t js[5];
    rt_jesd_status(r, js);
    LOG("radio: clocks %u, talise %u, ARM %u, linked %u, radio on %u; Tx mask %u, ORx%u %s, track 0x%02x\r\n",
        r->clocks_up, r->talise_up, r->arm_up, r->linked, r->radio_on, (unsigned)r->cfg.tx_mask,
        (unsigned)r->cfg.orx_input + 1, r->cfg.orx_enable ? "on" : "off", (unsigned)r->track_mask);
    LOG("  LO RF %u kHz, AUX %u kHz, locked 0x%x; Tx atten %u / %u mdB, ORx gain %u / %u\r\n",
        (unsigned)(r->lo_hz[0] / 1000u), (unsigned)(r->lo_hz[1] / 1000u), (unsigned)rt_lo_locked(r),
        r->tx_atten_mdb[0], r->tx_atten_mdb[1], r->orx_gain[0], r->orx_gain[1]);
    LOG("  JESD: FPGA Tx %u, ORx %u, deframer 0x%04x, framer 0x%02x, Tx link retries %u\r\n", (unsigned)js[0],
        (unsigned)js[1], (unsigned)js[2], (unsigned)js[3], (unsigned)r->tx_link_retries);
    jesd_tx_print();
    jesd_rx_print(ORX_JESD_BASE, "ORx link");
    ad9528_print_status();
}

void kc705_radio_talise_print_cals(kc705_radio_talise_t *r)
{
    static const uint32_t bits[] = {KC705_TRACK_ORX1_QEC, KC705_TRACK_ORX2_QEC, KC705_TRACK_TX1_LOL,
                                    KC705_TRACK_TX2_LOL, KC705_TRACK_TX1_QEC, KC705_TRACK_TX2_QEC};
    static const char *names[] = {"ORx1 QEC", "ORx2 QEC", "Tx1 LOL", "Tx2 LOL", "Tx1 QEC", "Tx2 QEC"};
    uint32_t d = 0, e = 0, v[6];
    unsigned i;
    if (rt_cal_status(r, &d, &e)) {
        LOG("radio not initialised\r\n");
        return;
    }
    LOG("init cals: last request 0x%05x, done since power-up 0x%05x, failed 0x%05x\r\n",
        (unsigned)r->init_cals_req, (unsigned)d, (unsigned)e);
    for (i = 0; i < 6; i++) {
        if (!(r->track_mask & bits[i])) continue;
        if (!rt_track_cal_status(r, bits[i], v))
            LOG("  %-8s err %u, %u%%, metric %u, iter %u, updates %u, pending 0x%02x\r\n", names[i],
                (unsigned)v[0], (unsigned)v[1], (unsigned)v[2], (unsigned)v[3], (unsigned)v[4], (unsigned)v[5]);
    }
}
