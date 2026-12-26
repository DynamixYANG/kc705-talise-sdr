// SPDX-License-Identifier: MIT
/* Polled AXI IIC dynamic mode. The address and register layout match the ADI KC705
 * base design and the Xilinx AXI IIC core (PG090). Keep the mux selection and transfer
 * together by servicing the RPC mailbox only outside these bounded transactions. */
#include "board_iic.h"

#include "board.h"

#define IIC_BASE       0x41600000u
#define IIC_IISR       (IIC_BASE + 0x020u)
#define IIC_RESET      (IIC_BASE + 0x040u)
#define IIC_CR         (IIC_BASE + 0x100u)
#define IIC_SR         (IIC_BASE + 0x104u)
#define IIC_TX         (IIC_BASE + 0x108u)
#define IIC_RX         (IIC_BASE + 0x10Cu)
#define IIC_RX_PIRQ    (IIC_BASE + 0x120u)
#define IIC_ARB_LOST   0x01u
#define IIC_TX_ERROR   0x02u
#define IIC_BUS_FREE   0x10u
#define IIC_BUSY       0x04u
#define IIC_RX_EMPTY   0x40u
#define IIC_START      0x100u
#define IIC_STOP       0x200u
#define IIC_TIMEOUT_TICKS (100000u * TICKS_PER_US)

static void iic_reset(void)
{
    reg_wr(IIC_RESET, 0x0Au);
    reg_wr(IIC_RX_PIRQ, 15);
    reg_wr(IIC_CR, 0x03); /* enable + reset TX FIFO */
    reg_wr(IIC_CR, 0x01);
}

static int iic_failed(int rc)
{
    iic_reset();
    return rc;
}

int kc705_board_iic_transfer(uint8_t addr, const uint8_t *write, unsigned write_count,
                            uint8_t *read, unsigned read_count)
{
    static int initialized;
    const uint32_t started = ticks();
    if (!initialized) {
        iic_reset();
        initialized = 1;
    }
    while (reg_rd(IIC_SR) & IIC_BUSY)
        if ((uint32_t)(ticks() - started) >= IIC_TIMEOUT_TICKS)
            return iic_failed(KC705_IIC_TIMEOUT);
    reg_wr(IIC_IISR, reg_rd(IIC_IISR)); /* interrupt status is toggle-on-write */
    reg_wr(IIC_TX, IIC_START | ((uint32_t)addr << 1) | (write_count ? 0u : 1u));
    /* a plain read (no register pointer, as the bus scan does): the core starts only once the byte count is queued */
    if (!write_count) reg_wr(IIC_TX, IIC_STOP | read_count);
    /* Clear BUS_FREE while this transfer owns the bus. A stale idle indication
     * must not be interpreted as a completed transaction. */
    while (!(reg_rd(IIC_SR) & IIC_BUSY)) {
        const uint32_t irq = reg_rd(IIC_IISR);
        if (irq & IIC_ARB_LOST) return iic_failed(KC705_IIC_ARB_LOST);
        if (irq & IIC_TX_ERROR) return iic_failed(KC705_IIC_NACK);
        if ((uint32_t)(ticks() - started) >= IIC_TIMEOUT_TICKS)
            return iic_failed(KC705_IIC_TIMEOUT);
    }
    if (reg_rd(IIC_IISR) & IIC_BUS_FREE) reg_wr(IIC_IISR, IIC_BUS_FREE);

    /* Hold the bus between the register address and read with a repeated START. */
    if (write_count) {
        for (unsigned i = 0; i < write_count; ++i)
            reg_wr(IIC_TX, write[i] | ((!read_count && i + 1 == write_count) ? IIC_STOP : 0));
    }
    if (read_count && write_count) {
        reg_wr(IIC_TX, IIC_START | ((uint32_t)addr << 1) | 1u);
        reg_wr(IIC_TX, IIC_STOP | read_count);
    }

    for (unsigned received = 0;;) {
        const uint32_t irq = reg_rd(IIC_IISR);
        const uint32_t status = reg_rd(IIC_SR);
        if (irq & IIC_ARB_LOST) return iic_failed(KC705_IIC_ARB_LOST);
        if (received < read_count && !(status & IIC_RX_EMPTY)) {
            read[received++] = (uint8_t)reg_rd(IIC_RX);
            continue;
        }
        /* The AXI IIC sees the terminating NACK on the final read byte as TX_ERROR. */
        if ((irq & IIC_TX_ERROR) && (received < read_count || read_count == 0))
            return iic_failed(KC705_IIC_NACK);
        if ((irq & IIC_BUS_FREE) && !(status & IIC_BUSY))
            return received == read_count ? 0 : iic_failed(KC705_IIC_NACK);
        if ((uint32_t)(ticks() - started) >= IIC_TIMEOUT_TICKS)
            return iic_failed(KC705_IIC_TIMEOUT);
    }
}

int kc705_board_iic_select(uint8_t mask)
{
    return kc705_board_iic_transfer(0x74, &mask, 1, NULL, 0) ? KC705_IIC_MUX_FAIL : 0;
}
