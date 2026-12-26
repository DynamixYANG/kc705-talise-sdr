// SPDX-License-Identifier: MIT
/* Board telemetry into the MON block. The MicroBlaze writes through dp_core's private firmware port
 * (0x7C020000 + offset within the MON block); hosts read them at 0xA000 + offset and cannot write them.
 * PMBus: only PAGE (volatile page select) is ever written to the UCD9248s; everything else is a read. */
#include "telemetry.h"

#include "board.h"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc.h"

#define MON_PORT 0x7C020000u
#define XADC_BASE 0x44B00000u  /* XADC Wizard, continuous sequencer */
/* 0: never touch the board's UCD9248 power controllers. v1.3 (no PEC, controller reset in the middle of a transfer)
 * made the KC705 switch its rails off, and so did v1.5 (with PEC and retry) after about 20 min (2026-12-14,
 * docs/build-records). Off by default until the cause is known. */
#ifndef KC705_PMBUS_POLL
#define KC705_PMBUS_POLL 0
#endif

#define IIC_BASE 0x41610000u   /* axi_iic_pmbus, 100 kHz */

/* AXI IIC (PG090), dynamic controller mode */
#define IIC_ISR 0x020u
#define IIC_SOFTR 0x040u
#define IIC_CR 0x100u
#define IIC_SR 0x104u
#define IIC_TX 0x108u
#define IIC_RX 0x10Cu
#define IIC_RX_PIRQ 0x120u
#define IIC_ISR_ARB_LOST 0x01u
#define IIC_ISR_TX_ERROR 0x02u
#define IIC_SR_BUS_BUSY 0x04u
#define IIC_SR_RX_EMPTY 0x40u
#define IIC_SR_TX_EMPTY 0x80u
#define IIC_START 0x100u
#define IIC_STOP 0x200u

#define PMBUS_PAGE 0x00u
#define PMBUS_VOUT_MODE 0x20u
#define PMBUS_STATUS_WORD 0x79u
#define PMBUS_READ_VOUT 0x8Bu
#define PMBUS_READ_IOUT 0x8Cu
#define PMBUS_READ_TEMPERATURE_1 0x8Du

/* UG810 power system: rail id = device x 4 + page. UG810 gives the UCD9248 addresses as 52, 53 and 54 in
 * decimal (7-bit 0x34..0x36, confirmed on the board: 0x52 does not acknowledge). */
static const kc705_rail_t rails[] = {
    {0, 52, 0, "VCCINT"},    {1, 52, 1, "VCCAUX"},    {2, 52, 2, "VCC3V3"},     {3, 52, 3, "VADJ"},
    {4, 53, 0, "VCC2V5"},    {5, 53, 1, "VCC1V5"},    {6, 53, 2, "MGTAVCC"},    {7, 53, 3, "MGTAVTT"},
    {8, 54, 0, "VCCAUX_IO"}, {9, 54, 1, "VCCBRAM"},   {10, 54, 2, "MGTVCCAUX"},
};
#define N_RAILS (sizeof(rails) / sizeof(rails[0]))

static int have_mon, have_xadc, have_pmbus;
static uint32_t valid, seq, pmbus_seq, pmbus_valid, rail_next, t_slow, t_rail;

/* off is the host register offset (KC705_MON_*, 0xAxxx); the firmware port is only the 4 KB MON block */
static void mon_wr(uint32_t off, uint32_t v) { reg_wr(MON_PORT + (off & 0xFFFu), v); }
static uint32_t sys_rd(uint32_t off) { return reg_rd(KC705_MICROBLAZE_REG_BASE + off); }

/* ---- PMBus ------------------------------------------------------------------------------------------- */

static void iic_reset(void)
{
    reg_wr(IIC_BASE + IIC_SOFTR, 0xA);
    reg_wr(IIC_BASE + IIC_RX_PIRQ, 0x0F);
    reg_wr(IIC_BASE + IIC_CR, 0x2); /* clear the Tx FIFO */
    reg_wr(IIC_BASE + IIC_CR, 0x1); /* enable */
}

/* waits until (SR & mask) == want; -1 on a bus error, -2 after 35 ms (the SMBus limit for clock stretching: a
 * shorter wait resets the controller in the middle of a transfer and the next reads return another's bytes) */
static int iic_wait(uint32_t mask, uint32_t want)
{
    uint32_t t0 = ticks();
    for (;;) {
        /* the bus-idle wait ignores the flags: the not-acknowledge that ends every read is still set then */
        if (mask != IIC_SR_BUS_BUSY && (reg_rd(IIC_BASE + IIC_ISR) & (IIC_ISR_ARB_LOST | IIC_ISR_TX_ERROR))) {
            /* a receive ends with a not-acknowledge that also sets TX_ERROR: only fatal while data is due */
            if (!(mask == IIC_SR_RX_EMPTY && !(reg_rd(IIC_BASE + IIC_SR) & IIC_SR_RX_EMPTY))) return -1;
        }
        if ((reg_rd(IIC_BASE + IIC_SR) & mask) == want) return 0;
        if ((uint32_t)(ticks() - t0) > 35000u * TICKS_PER_US) return -2;
    }
}

static void iic_clear_isr(void) { reg_wr(IIC_BASE + IIC_ISR, reg_rd(IIC_BASE + IIC_ISR)); } /* toggle-on-write */

/* SMBus Packet Error Code: CRC-8 x^8 + x^2 + x + 1, start 0, over every byte including the address bytes */
static uint8_t pmbus_pec(uint8_t crc, uint8_t byte)
{
    crc ^= byte;
    for (int i = 0; i < 8; i++) crc = (uint8_t)((crc & 0x80u) ? ((unsigned)crc << 1) ^ 0x07u : (unsigned)crc << 1);
    return crc;
}

/* The UCD9248 also runs the regulation loops: leave it time between transactions (none was left when the board
 * lost its rails with polling on). Call before every START. */
#define PMBUS_GAP_US 2000u
static uint32_t pmbus_last;

static void pmbus_gap(void)
{
    while ((uint32_t)(ticks() - pmbus_last) < PMBUS_GAP_US * TICKS_PER_US) {}
}

/* after an error: let the controller finish (STOP) before resetting it, so no transfer is cut in the middle */
static void iic_recover(void)
{
    uint32_t t0 = ticks();
    while ((reg_rd(IIC_BASE + IIC_SR) & IIC_SR_BUS_BUSY) && (uint32_t)(ticks() - t0) < 35000u * TICKS_PER_US) {}
    iic_reset();
}

/* write one data byte after a command code, with PEC: the device ignores the write when a byte got corrupted */
static int pmbus_write_once(uint8_t addr, uint8_t cmd, uint8_t v)
{
    const uint8_t pec = pmbus_pec(pmbus_pec(pmbus_pec(0, (uint8_t)(addr << 1)), cmd), v);
    int r = iic_wait(IIC_SR_BUS_BUSY, 0);
    if (r) goto fail;
    pmbus_gap();
    iic_clear_isr();
    reg_wr(IIC_BASE + IIC_TX, IIC_START | ((uint32_t)addr << 1));
    reg_wr(IIC_BASE + IIC_TX, cmd);
    reg_wr(IIC_BASE + IIC_TX, v);
    reg_wr(IIC_BASE + IIC_TX, IIC_STOP | pec);
    r = iic_wait(IIC_SR_TX_EMPTY | IIC_SR_BUS_BUSY, IIC_SR_TX_EMPTY);
    pmbus_last = ticks();
    if (!r) return 0;
fail:
    iic_recover();
    pmbus_last = ticks();
    return r;
}

/* read n (1 or 2) bytes of a command, little endian, and check the PEC that follows them */
static int pmbus_read_once(uint8_t addr, uint8_t cmd, unsigned n, uint16_t *out)
{
    unsigned i;
    uint16_t v = 0;
    uint8_t pec = pmbus_pec(pmbus_pec(pmbus_pec(0, (uint8_t)(addr << 1)), cmd), (uint8_t)((addr << 1) | 1u));
    int r = iic_wait(IIC_SR_BUS_BUSY, 0);
    if (r) goto fail;
    pmbus_gap();
    iic_clear_isr();
    for (i = 0; i < 16 && !(reg_rd(IIC_BASE + IIC_SR) & IIC_SR_RX_EMPTY); i++) (void)reg_rd(IIC_BASE + IIC_RX);
    reg_wr(IIC_BASE + IIC_TX, IIC_START | ((uint32_t)addr << 1));
    reg_wr(IIC_BASE + IIC_TX, cmd);
    reg_wr(IIC_BASE + IIC_TX, IIC_START | ((uint32_t)addr << 1) | 1u);
    reg_wr(IIC_BASE + IIC_TX, IIC_STOP | (n + 1u));
    for (i = 0; i <= n; i++) {
        uint8_t b;
        r = iic_wait(IIC_SR_RX_EMPTY, 0);
        if (r) goto fail;
        b = (uint8_t)reg_rd(IIC_BASE + IIC_RX);
        if (i < n) {
            v |= (uint16_t)((uint16_t)b << (8 * i));
            pec = pmbus_pec(pec, b);
        } else if (b != pec) {
            r = -3;
            goto fail;
        }
    }
    if (!(reg_rd(IIC_BASE + IIC_SR) & IIC_SR_RX_EMPTY)) { r = -3; goto fail; }   /* more bytes than asked */
    iic_wait(IIC_SR_BUS_BUSY, 0); /* the STOP comes after the last byte */
    pmbus_last = ticks();
    *out = v;
    return 0;
fail:
    iic_recover();
    pmbus_last = ticks();
    return r;
}

/* bus errors are sporadic (about 1 in 40000 on the bench): one retry; the counters are read over JTAG */
volatile uint32_t pmbus_errors, pmbus_failures;

static int pmbus_write_byte(uint8_t addr, uint8_t cmd, uint8_t v)
{
    int r = pmbus_write_once(addr, cmd, v);
    if (!r) return 0;
    pmbus_errors++;
    r = pmbus_write_once(addr, cmd, v);
    if (r) { pmbus_errors++; pmbus_failures++; }
    return r;
}

static int pmbus_read(uint8_t addr, uint8_t cmd, unsigned n, uint16_t *out)
{
    int r = pmbus_read_once(addr, cmd, n, out);
    if (!r) return 0;
    pmbus_errors++;
    r = pmbus_read_once(addr, cmd, n, out);
    if (r) { pmbus_errors++; pmbus_failures++; }
    return r;
}

static int32_t scale_milli(int32_t mant, int exp)
{
    int64_t v = (int64_t)mant * 1000;
    v = exp >= 0 ? v * ((int64_t)1 << exp) : v / ((int64_t)1 << -exp);
    return (int32_t)v;
}

static int32_t linear11_milli(uint16_t w)
{
    int exp = (int)(w >> 11);
    int32_t mant = (int32_t)(w & 0x7FF);
    if (exp > 15) exp -= 32;
    if (mant > 1023) mant -= 2048;
    return scale_milli(mant, exp);
}

static void poll_rail(void)
{
    const kc705_rail_t *q = &rails[rail_next];
    uint32_t base = KC705_MON_RAIL_VOUT_MV + 0x10u * q->id, bit = 1u << q->id;
    uint16_t mode = 0, vout = 0, iout = 0, temp = 0, status = 0;
    uint8_t cmd = PMBUS_PAGE;
    int r = pmbus_write_byte((uint8_t)q->addr, PMBUS_PAGE, (uint8_t)q->page);
    if (!r) { cmd = PMBUS_VOUT_MODE; r = pmbus_read((uint8_t)q->addr, cmd, 1, &mode); }
    /* linear format with a negative exponent (the UCD9248 reports 0x14): anything else is a garbled read */
    if (!r && (mode & 0xF0u) != 0x10u) { r = -4; iic_recover(); }
    if (!r) { cmd = PMBUS_READ_VOUT; r = pmbus_read((uint8_t)q->addr, cmd, 2, &vout); }
    if (!r) { cmd = PMBUS_READ_IOUT; r = pmbus_read((uint8_t)q->addr, cmd, 2, &iout); }
    if (!r) { cmd = PMBUS_READ_TEMPERATURE_1; r = pmbus_read((uint8_t)q->addr, cmd, 2, &temp); }
    if (!r) { cmd = PMBUS_STATUS_WORD; r = pmbus_read((uint8_t)q->addr, cmd, 2, &status); }
    if (!r) {
        int exp = mode & 0x1F;
        if (exp > 15) exp -= 32;
        mon_wr(base + 0x0, (uint32_t)scale_milli(vout, exp));
        mon_wr(base + 0x4, (uint32_t)linear11_milli(iout));
        mon_wr(base + 0x8, (uint32_t)linear11_milli(temp));
        mon_wr(base + 0xC, status | ((uint32_t)q->id << 16));
        pmbus_valid |= bit;
    } else {
        pmbus_valid &= ~bit;
        mon_wr(KC705_MON_PMBUS_ERR, q->addr | ((uint32_t)cmd << 8) | ((uint32_t)(-r) << 16));
    }
    if (++rail_next == N_RAILS) {
        rail_next = 0;
        mon_wr(KC705_MON_PMBUS_VALID, pmbus_valid);
        mon_wr(KC705_MON_PMBUS_SEQ, ++pmbus_seq);
        if (pmbus_valid) valid |= 1u << 7; else valid &= ~(1u << 7);
    }
}

/* ---- XADC and radio ---------------------------------------------------------------------------------- */

static uint32_t xadc_raw(uint32_t off) { return (reg_rd(XADC_BASE + off) >> 4) & 0xFFFu; }
static uint32_t temp_mc(uint32_t raw) { return (uint32_t)((int32_t)((uint64_t)raw * 503975u / 4096u) - 273150); }
static uint32_t supply_mv(uint32_t raw) { return raw * 3000u / 4096u; }

static void poll_slow(const kc705_rpc_server_t *srv, const kc705_radio_talise_t *radio)
{
    if (have_xadc && !xadc_raw(0x200)) {
        valid &= ~(1u << 0);               /* no conversions (XADC supply / reference): report nothing */
    } else if (have_xadc) {
        mon_wr(KC705_MON_FPGA_TEMP_MC, temp_mc(xadc_raw(0x200)));
        mon_wr(KC705_MON_FPGA_TEMP_MAX_MC, temp_mc(xadc_raw(0x280)));
        mon_wr(KC705_MON_VCCINT_MV, supply_mv(xadc_raw(0x204)));
        mon_wr(KC705_MON_VCCAUX_MV, supply_mv(xadc_raw(0x208)));
        mon_wr(KC705_MON_VCCBRAM_MV, supply_mv(xadc_raw(0x218)));
        valid |= 1u << 0;
    }
    if (radio->arm_up && srv->job.state != KC705_JOB_RUNNING) {
        int32_t t = 0;
        if (!kc705_radio_talise_ops.temperature((void *)radio, &t)) {
            mon_wr(KC705_MON_AD_TEMP_MC, (uint32_t)t);
            valid |= 1u << 1;
        }
    }
    if (radio->talise_up) {
        uint32_t in = radio->cfg.orx_input & 1u;
        uint32_t lock = kc705_radio_talise_ops.lo_locked((void *)radio);
        mon_wr(KC705_MON_TX_ATTEN_MDB, radio->tx_atten_mdb[0]);
        mon_wr(KC705_MON_TX_ATTEN_MDB + 4, radio->tx_atten_mdb[1]);
        mon_wr(KC705_MON_ORX_GAIN, (radio->orx_gain[in] & 0xFFu) | (in << 8));
        mon_wr(KC705_MON_PLL_LOCK, lock);
        mon_wr(KC705_MON_RF_LO_HZ_LO, (uint32_t)radio->lo_hz[0]);
        mon_wr(KC705_MON_RF_LO_HZ_HI, (uint32_t)(radio->lo_hz[0] >> 32));
        mon_wr(KC705_MON_AUX_LO_HZ_LO, (uint32_t)radio->lo_hz[1]);
        mon_wr(KC705_MON_AUX_LO_HZ_HI, (uint32_t)(radio->lo_hz[1] >> 32));
        mon_wr(KC705_MON_TRACK_CALS, radio->track_mask & 0xFFFFu);
        valid |= (1u << 3) | (1u << 4);
    } else {
        valid &= ~((1u << 1) | (1u << 3) | (1u << 4));
    }
    mon_wr(KC705_MON_VALID, valid);
    mon_wr(KC705_MON_SEQ, ++seq);
}

/* ---- public ------------------------------------------------------------------------------------------ */

uint32_t telemetry_init(void)
{
    /* images without these features have no XADC / IIC core at these addresses: never touch them there */
    uint32_t features = sys_rd(KC705_SYS_FEATURES), caps = sys_rd(KC705_SYS_CAPS), fw = 0;
    have_mon = !!(features & KC705_SYS_FEATURES_MON_MASK);
    have_xadc = have_mon && (caps & KC705_SYS_CAPS_XADC_MASK);
    have_pmbus = KC705_PMBUS_POLL && have_mon && (features & KC705_SYS_FEATURES_PMBUS_MASK);
    if (have_pmbus) iic_reset();
    if (have_mon) mon_wr(KC705_MON_PERIOD_MS, 1000);
    if (have_xadc) fw |= 1u << 17; /* XADC */
    if (have_pmbus) fw |= 1u << 16; /* PMBUS */
    return fw;
}

void telemetry_poll(const kc705_rpc_server_t *srv, const kc705_radio_talise_t *radio)
{
    uint32_t now;
    if (!have_mon) return;
    now = ticks();
    if (have_pmbus && (uint32_t)(now - t_rail) >= 1000000u * TICKS_PER_US) {
        t_rail = now;
        poll_rail();
    }
    if ((uint32_t)(now - t_slow) >= 1000000u * TICKS_PER_US) {
        t_slow = now;
        poll_slow(srv, radio);
    }
}

const kc705_rail_t *telemetry_rails(unsigned *n)
{
    *n = have_pmbus ? N_RAILS : 0;
    return rails;
}
