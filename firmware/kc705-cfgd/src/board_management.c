// SPDX-License-Identifier: MIT
#include "board_management.h"

#include <string.h>

#include "board.h"
#include "board_iic.h"
#include "kc705/kc705_rpc.h"
#include "spi.h"

#define MAX_CLOCK_PAIRS 500u
#define IIC_MAX_READ 255u
#define SPI_TIMEOUT_CODE 0x2001

static const struct ad9528_cfg default_clock = {.dev_clk_hz = 245760000u, .sysref_hz = 960000u};
static uint32_t staged[MAX_CLOCK_PAIRS], saved[MAX_CLOCK_PAIRS];
static size_t staged_count, saved_count;
static uint32_t apply_flags;
static int applying;
static int si5324_started;

static int pack_bytes(uint32_t *reply, uint32_t *nr, const uint8_t *bytes, uint32_t count)
{
    *nr = 1 + (count + 3u) / 4u;
    memset(reply, 0, *nr * sizeof(*reply));
    reply[0] = count;
    for (uint32_t i = 0; i < count; ++i)
        reply[1 + i / 4u] |= (uint32_t)bytes[i] << (8u * (i % 4u));
    return 0;
}

static int spi_read_rpc(uint32_t dev, uint32_t addr, uint32_t count, uint32_t *reply, uint32_t *nr)
{
    uint8_t bytes[256];
    const uint32_t limit = dev ? 0x1FFFu : 0x7FFFu;
    if (dev > 1 || addr > limit || !count || count > sizeof(bytes) || count - 1 > limit - addr)
        return -(int)KC705_RPC_ST_BAD_ARG;
    for (uint32_t i = 0; i < count; ++i)
        if (spi_reg_read(dev, (uint16_t)(addr + i), &bytes[i])) return SPI_TIMEOUT_CODE;
    return pack_bytes(reply, nr, bytes, count);
}

static int iic_finish(int result)
{
    const int restore = kc705_board_iic_select(1); /* return to mux channel 0 */
    return result ? result : restore;
}

static int iic_xfer(const uint32_t *a, uint32_t *reply, uint32_t *nr)
{
    uint8_t bytes[256], pointer = (uint8_t)a[4];
    if (a[0] != 0 || a[1] > 7 || a[2] < 8 || a[2] >= 0x78 ||
        a[3] > 1 || a[4] > 0xFF || !a[5] || a[5] > sizeof(bytes))
        return -(int)KC705_RPC_ST_BAD_ARG;
    if (a[2] == 0x74 || a[2] == 0x68) return -(int)KC705_RPC_ST_DENIED;
    int rc = kc705_board_iic_select((uint8_t)(1u << a[1]));
    if (!rc) {
        /* The dynamic count field is eight bits. Continue with the device's read pointer. */
        const unsigned chunk = a[5] > IIC_MAX_READ ? IIC_MAX_READ : a[5];
        rc = kc705_board_iic_transfer((uint8_t)a[2], &pointer, a[3], bytes, chunk);
        if (!rc && chunk < a[5])
            rc = kc705_board_iic_transfer((uint8_t)a[2], NULL, 0, bytes + chunk, a[5] - chunk);
    }
    rc = iic_finish(rc);
    return rc ? rc : pack_bytes(reply, nr, bytes, a[5]);
}

static int iic_scan(uint32_t bus, uint32_t channel, uint32_t *reply, uint32_t *nr)
{
    uint8_t value;
    if (bus != 0 || channel > 7) return -(int)KC705_RPC_ST_BAD_ARG;
    int rc = kc705_board_iic_select((uint8_t)(1u << channel));
    memset(reply, 0, 4 * sizeof(*reply));
    for (unsigned addr = 8; !rc && addr < 0x78; ++addr) {
        if (addr == 0x68 || addr == 0x74) continue;
        const int probe = kc705_board_iic_transfer((uint8_t)addr, NULL, 0, &value, 1);
        if (!probe) reply[addr / 32u] |= 1u << (addr % 32u);
        else if (probe != KC705_IIC_NACK) rc = probe;
    }
    rc = iic_finish(rc);
    if (!rc) *nr = 4;
    return rc;
}

static int eeprom_read(uint32_t target, uint32_t offset, uint32_t count, uint32_t *reply, uint32_t *nr)
{
    uint8_t bytes[1024];
    if (target > 2 || !count) return -(int)KC705_RPC_ST_BAD_ARG;
    const uint32_t capacity = target == 2 ? sizeof(bytes) : 256u;
    if (offset >= capacity || count > capacity - offset) return -(int)KC705_RPC_ST_RANGE;
    int rc = kc705_board_iic_select((uint8_t)(1u << (target + 1)));
    for (uint32_t filled = 0; !rc && filled < count;) {
        const uint32_t address = offset + filled;
        const uint8_t pointer = (uint8_t)address;
        const uint32_t page_left = 256u - pointer;
        uint32_t chunk = count - filled;
        if (chunk > page_left) chunk = page_left;
        if (chunk > IIC_MAX_READ) chunk = IIC_MAX_READ;
        const uint8_t slave = target == 2 ? (uint8_t)(0x54u | (address >> 8)) : 0x50u;
        rc = kc705_board_iic_transfer(slave, &pointer, 1, bytes + filled, chunk);
        filled += chunk;
    }
    rc = iic_finish(rc);
    return rc ? rc : pack_bytes(reply, nr, bytes, count);
}

int kc705_si5324_start(void)
{
    /* KC705 taxi 10G example, si5324_i2c_init.sv, documented in R4/F2 handoff.
     * Free-run from 114.285 MHz crystal, N2=150001, N3=30476, N1=9*4. */
    static const uint8_t program[][2] = {
        {0, 0x54}, {1, 0xE4}, {2, 0x12}, {3, 0x15}, {4, 0x92}, {10, 0x08},
        {11, 0x40}, {25, 0xA0}, {31, 0x00}, {32, 0x00}, {33, 0x03},
        {40, 0xC2}, {41, 0x49}, {42, 0xEF}, {43, 0x00}, {44, 0x77}, {45, 0x0B},
        {46, 0x00}, {47, 0x77}, {48, 0x0B}, {136, 0x40},
    };
    delay_ms(30);
    int rc = kc705_board_iic_select(0x80);
    for (size_t i = 0; !rc && i < sizeof(program) / sizeof(program[0]); ++i)
        rc = kc705_board_iic_transfer(0x68, program[i], 2, NULL, 0);
    rc = iic_finish(rc);
    si5324_started = !rc;
    return rc;
}

int kc705_si5324_locked(void)
{
    uint8_t pointer = 130, status = 0;
    if (!si5324_started) return 0;
    int rc = kc705_board_iic_select(0x80);
    if (!rc) rc = kc705_board_iic_transfer(0x68, &pointer, 1, &status, 1);
    rc = iic_finish(rc);
    return !rc && !(status & 1u); /* LOL_INT in register 130 */
}

int kc705_clock_apply_begin(void *ctx, uint32_t flags)
{
    (void)ctx;
    if ((flags & 2u) == 0) {
        apply_flags = flags;
        applying = 1;
    }
    return 0;
}

void kc705_clock_apply_finish(void *ctx, int success)
{
    (void)ctx;
    if (success && (apply_flags & 1u)) {
        memcpy(saved, staged, staged_count * sizeof(*staged));
        saved_count = staged_count;
    }
    applying = 0;
}

int kc705_clock_setup(const struct ad9528_cfg *cfg)
{
    return applying ? ad9528_setup_pairs(cfg, staged, staged_count) : ad9528_setup_pairs(cfg, saved, saved_count);
}

static int clock_stage(const uint32_t *a, uint32_t n, uint32_t *reply, uint32_t *nr)
{
    if (n < 2 || a[0] > 2 || a[1] != n - 2 || (a[0] != 1 && a[1]))
        return -(int)KC705_RPC_ST_BAD_ARG;
    if (a[0] == 0) staged_count = 0;
    else if (a[0] == 2) staged_count = ad9528_default_pairs(&default_clock, staged);
    else {
        /* Validate the whole append before publishing any part of it. */
        if (a[1] > MAX_CLOCK_PAIRS - staged_count) return -(int)KC705_RPC_ST_RANGE;
        for (uint32_t i = 2; i < n; ++i)
            if ((a[i] >> 8) > 0x1FFFu || !ad9528_config_address((uint16_t)(a[i] >> 8)))
                return -(int)KC705_RPC_ST_DENIED;
        memcpy(staged + staged_count, a + 2, a[1] * sizeof(*a));
        staged_count += a[1];
    }
    reply[0] = (uint32_t)staged_count;
    *nr = 1;
    return 0;
}

static uint32_t clock_status_flags(uint32_t rb)
{
    return ((rb & 0x0Fu) << 16) |
           ((rb & AD9528_RB_VCXO_OK) ? 1u << 20 : 0) |
           ((rb & AD9528_RB_CALIBRATING) ? 1u << 21 : 0);
}

static int clock_status(uint32_t *reply, uint32_t *nr)
{
    uint32_t rb;
    uint8_t fb, r1;
    if (ad9528_readback(&rb) || ad9528_read(0x201, &fb) || ad9528_read(0x207, &r1)) return SPI_TIMEOUT_CODE;
    r1 &= 0x1Fu;
    reply[0] = rb & 0xFFu;
    reply[1] = rb >> 8;
    reply[2] = clock_status_flags(rb);
    reply[3] = AD9528_VCXO_HZ;
    reply[4] = r1 ? (uint32_t)((uint64_t)AD9528_VCXO_HZ * (4u * (fb & 0x3Fu) + (fb >> 6)) / r1) : 0;
    *nr = 5;
    return 0;
}

static int clock_sysref(uint32_t mode, uint32_t pulses)
{
    int rc;
    switch (mode) {
    case 0: pulses = 1; /* fall through */
    case 1:
        if (pulses != 1 && pulses != 2 && pulses != 4 && pulses != 6 && pulses != 8)
            return -(int)KC705_RPC_ST_BAD_ARG;
        rc = ad9528_sysref_nshot_pin(pulses);
        if (!rc) {
            gpio_set(G_AD9528_SREQ, G_AD9528_SREQ);
            delay_us(100);
            gpio_set(G_AD9528_SREQ, 0);
        }
        break;
    case 2: rc = ad9528_sysref_continuous(); break;
    case 3: rc = ad9528_sysref_stop(); break;
    default: return -(int)KC705_RPC_ST_BAD_ARG;
    }
    return rc ? SPI_TIMEOUT_CODE : 0;
}

int kc705_board_management_rpc(uint16_t op, const uint32_t *a, uint32_t n,
                              uint32_t *reply, uint32_t *nr)
{
    switch (op) {
    case KC705_OP_SPI_READ:
        if (n != 3) return -(int)KC705_RPC_ST_BAD_ARG;
        return spi_read_rpc(a[0], a[1], a[2], reply, nr);
    case KC705_OP_SPI_WRITE:
        if (n != 3 || a[0] > 1 || a[1] > (a[0] ? 0x1FFFu : 0x7FFFu) || a[2] > 0xFFu)
            return -(int)KC705_RPC_ST_BAD_ARG;
        cprintf("RPC SPI_WRITE dev %u addr 0x%04x value 0x%02x\r\n", (unsigned)a[0], (unsigned)a[1], (unsigned)a[2]);
        return spi_reg_write(a[0], (uint16_t)a[1], (uint8_t)a[2]) ? SPI_TIMEOUT_CODE : 0;
    case KC705_OP_I2C_XFER:
        if (n != 6) return -(int)KC705_RPC_ST_BAD_ARG;
        return iic_xfer(a, reply, nr);
    case KC705_OP_I2C_SCAN:
        if (n != 2) return -(int)KC705_RPC_ST_BAD_ARG;
        return iic_scan(a[0], a[1], reply, nr);
    case KC705_OP_EEPROM_READ:
        if (n != 3) return -(int)KC705_RPC_ST_BAD_ARG;
        return eeprom_read(a[0], a[1], a[2], reply, nr);
    case KC705_OP_AD9528_STATUS:
        return clock_status(reply, nr);
    case KC705_OP_AD9528_REG_READ:
        if (n != 2) return -(int)KC705_RPC_ST_BAD_ARG;
        return spi_read_rpc(1, a[0], a[1], reply, nr);
    case KC705_OP_AD9528_STAGE:
        return clock_stage(a, n, reply, nr);
    case KC705_OP_AD9528_STAGED_GET:
        if (n != 1 || a[0] > staged_count) return -(int)KC705_RPC_ST_BAD_ARG;
        reply[0] = (uint32_t)staged_count - a[0];
        memcpy(reply + 1, staged + a[0], reply[0] * sizeof(*reply));
        *nr = 1 + reply[0];
        return 0;
    case KC705_OP_AD9528_SYSREF:
        if (!n || n > 2 || (a[0] == 1 && n != 2)) return -(int)KC705_RPC_ST_BAD_ARG;
        return clock_sysref(a[0], n == 2 ? a[1] : 0);
    default:
        return -(int)KC705_RPC_ST_BAD_OPCODE;
    }
}
