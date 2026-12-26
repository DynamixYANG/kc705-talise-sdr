// SPDX-License-Identifier: MIT
/* PMBus error-rate bench for the KC705 UCD9248s: standalone MicroBlaze program, JTAG-loaded, no flash write.
 * Only PAGE writes (with PEC) and reads. Each configuration (SCL rate, gap between transactions) runs N_TRANS
 * transactions; errors are counted by command and by kind into `bench`, which the host reads over JTAG. */
#include <stdint.h>

#define TIMER_BASE 0x41C00000u
#define IIC_BASE 0x41610000u
#define SOFTR 0x040u
#define ISR 0x020u
#define CR 0x100u
#define SR 0x104u
#define TXF 0x108u
#define RXF 0x10Cu
#define RX_PIRQ 0x120u
#define TSUSTA 0x128u /* TSUSTA TSUSTO THDSTA TSUDAT TBUF THIGH TLOW THDDAT */
#define SR_BUSY 0x04u
#define SR_RXE 0x40u
#define SR_TXE 0x80u
#define START 0x100u
#define STOP 0x200u
#define TICKS_PER_US 100u
#define N_TRANS 20000u

enum { E_NACK, E_TIMEOUT, E_PEC, E_VALUE, E_EXTRA, E_KINDS };
enum { C_PAGE, C_MODE, C_VOUT, C_IOUT, C_TEMP, C_STATUS, C_KINDS };

typedef struct {
    uint32_t scl_khz, gap_us, done, us, read2_us;
    uint32_t err[C_KINDS][E_KINDS];
    uint32_t by_addr[3];
    uint32_t n_sample, sample[8][2]; /* {kind<<24|cmd<<8|addr, b0|b1<<8|b2<<16|expected pec<<24} */
} result_t;

struct {
    uint32_t magic, cfg, n_cfg, timing_default[8];
    result_t r[16];
} bench;

static uint32_t timing[8];
static uint32_t rd(uint32_t a) { return *(volatile uint32_t *)a; }
static void wr(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static uint32_t ticks(void) { return rd(TIMER_BASE + 0x08); }
static void delay_us(uint32_t us) { uint32_t t0 = ticks(); while (ticks() - t0 < us * TICKS_PER_US) {} }

static uint8_t pec8(uint8_t c, uint8_t b)
{
    c ^= b;
    for (int i = 0; i < 8; i++) c = (uint8_t)((c & 0x80u) ? ((unsigned)c << 1) ^ 0x07u : (unsigned)c << 1);
    return c;
}

static void iic_reset(void)
{
    wr(IIC_BASE + SOFTR, 0xA);
    for (unsigned i = 0; i < 8; i++) wr(IIC_BASE + TSUSTA + 4 * i, timing[i]);
    wr(IIC_BASE + RX_PIRQ, 0x0F);
    wr(IIC_BASE + CR, 0x2);
    wr(IIC_BASE + CR, 0x1);
}

static int iic_wait(uint32_t mask, uint32_t want)
{
    uint32_t t0 = ticks();
    for (;;) {
        if (mask != SR_BUSY && (rd(IIC_BASE + ISR) & 3u)) {
            if (!(mask == SR_RXE && !(rd(IIC_BASE + SR) & SR_RXE))) return -1;
        }
        if ((rd(IIC_BASE + SR) & mask) == want) return 0;
        if (ticks() - t0 > 35000u * TICKS_PER_US) return -2;
    }
}

static void recover(void)
{
    uint32_t t0 = ticks();
    while ((rd(IIC_BASE + SR) & SR_BUSY) && ticks() - t0 < 35000u * TICKS_PER_US) {}
    iic_reset();
}

static int write_page(uint8_t a, uint8_t page)
{
    const uint8_t pec = pec8(pec8(pec8(0, (uint8_t)(a << 1)), 0x00), page);
    int r = iic_wait(SR_BUSY, 0);
    if (r) return r;
    wr(IIC_BASE + ISR, rd(IIC_BASE + ISR));
    wr(IIC_BASE + TXF, START | ((uint32_t)a << 1));
    wr(IIC_BASE + TXF, 0x00);
    wr(IIC_BASE + TXF, page);
    wr(IIC_BASE + TXF, STOP | pec);
    return iic_wait(SR_TXE | SR_BUSY, SR_TXE);
}

/* returns 0, -1, -2, -3 (PEC) or -5 (extra byte); b[0..n] are the bytes read, b[3] the expected PEC */
static int read_cmd(uint8_t a, uint8_t cmd, unsigned n, uint8_t b[4])
{
    uint8_t pec = pec8(pec8(pec8(0, (uint8_t)(a << 1)), cmd), (uint8_t)((a << 1) | 1u));
    unsigned i;
    int r = iic_wait(SR_BUSY, 0);
    if (r) return r;
    wr(IIC_BASE + ISR, rd(IIC_BASE + ISR));
    for (i = 0; i < 16 && !(rd(IIC_BASE + SR) & SR_RXE); i++) (void)rd(IIC_BASE + RXF);
    wr(IIC_BASE + TXF, START | ((uint32_t)a << 1));
    wr(IIC_BASE + TXF, cmd);
    wr(IIC_BASE + TXF, START | ((uint32_t)a << 1) | 1u);
    wr(IIC_BASE + TXF, STOP | (n + 1u));
    for (i = 0; i <= n; i++) {
        r = iic_wait(SR_RXE, 0);
        if (r) return r;
        b[i] = (uint8_t)rd(IIC_BASE + RXF);
        if (i < n) pec = pec8(pec, b[i]);
    }
    b[3] = pec;
    r = iic_wait(SR_BUSY, 0);
    if (r) return r;
    if (!(rd(IIC_BASE + SR) & SR_RXE)) return -5;
    return b[n] == pec ? 0 : -3;
}

static void run(result_t *res)
{
    static const uint8_t cmds[C_KINDS] = {0x00, 0x20, 0x8B, 0x8C, 0x8D, 0x79};
    static const uint8_t lens[C_KINDS] = {1, 1, 2, 2, 2, 2};
    static const uint8_t rails[11][2] = {{0x34, 0}, {0x34, 1}, {0x34, 2}, {0x34, 3}, {0x35, 0}, {0x35, 1},
                                         {0x35, 2}, {0x35, 3}, {0x36, 0}, {0x36, 1}, {0x36, 2}};
    uint32_t t0 = ticks(), us = 0, rail = 0, kind = 0;
    iic_reset();
    while (res->done < N_TRANS) {
        const uint8_t a = rails[rail][0], cmd = cmds[kind];
        uint8_t b[4] = {0, 0, 0, 0};
        int r, k = -1;
        uint32_t ts, d;
        delay_us(res->gap_us);
        ts = ticks();
        if (kind == C_PAGE) r = write_page(a, rails[rail][1]);
        else r = read_cmd(a, cmd, lens[kind], b);
        if (!r && kind == C_VOUT) res->read2_us = (ticks() - ts) / TICKS_PER_US;
        if (r == -1) k = E_NACK;
        else if (r == -2) k = E_TIMEOUT;
        else if (r == -3) k = E_PEC;
        else if (r == -5) k = E_EXTRA;
        else if (kind == C_MODE && b[0] != 0x14) k = E_VALUE;
        if (k >= 0) {
            res->err[kind][k]++;
            res->by_addr[a - 0x34]++;
            if (res->n_sample < 8) {
                res->sample[res->n_sample][0] = ((uint32_t)k << 24) | ((uint32_t)cmd << 8) | a;
                res->sample[res->n_sample][1] = b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
                res->n_sample++;
            }
            recover();
        }
        res->done++;
        if (++kind == C_KINDS) { kind = 0; if (++rail == 11) rail = 0; }
        d = (ticks() - t0) / TICKS_PER_US;
        t0 += d * TICKS_PER_US;
        us += d;
        res->us = us;
    }
}

int main(void)
{
    /* {SCL kHz, gap us}: the firmware's 100 kHz first, then slower and faster */
    static const uint16_t cfg[][2] = {{100, 2000}, {100, 200}, {100, 0}, {50, 2000}, {50, 0}, {25, 2000},
                                      {25, 0}, {200, 2000}, {200, 0}, {400, 2000}, {400, 0}, {100, 0}};
    wr(TIMER_BASE + 0x04, 0);
    wr(TIMER_BASE + 0x00, 1u << 5);
    wr(TIMER_BASE + 0x00, (1u << 7) | (1u << 4));
    wr(IIC_BASE + SOFTR, 0xA);
    for (unsigned i = 0; i < 8; i++) bench.timing_default[i] = rd(IIC_BASE + TSUSTA + 4 * i);
    bench.n_cfg = sizeof cfg / sizeof cfg[0];
    bench.magic = 0x504D4231u;
    for (bench.cfg = 0; bench.cfg < bench.n_cfg; bench.cfg++) {
        result_t *res = &bench.r[bench.cfg];
        res->scl_khz = cfg[bench.cfg][0];
        res->gap_us = cfg[bench.cfg][1];
        /* scale every bus timing with the period (the defaults are the 100 kHz ones) */
        for (unsigned i = 0; i < 8; i++) timing[i] = (uint32_t)((uint64_t)bench.timing_default[i] * 100u / res->scl_khz);
        run(res);
    }
    for (;;) {}
}
