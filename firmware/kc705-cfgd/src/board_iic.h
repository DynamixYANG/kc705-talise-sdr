// SPDX-License-Identifier: MIT
#ifndef KC705_BOARD_IIC_H
#define KC705_BOARD_IIC_H

#include <stdint.h>

#define KC705_IIC_NACK 0x1001
#define KC705_IIC_ARB_LOST 0x1003
#define KC705_IIC_TIMEOUT 0x1004
#define KC705_IIC_MUX_FAIL 0x1005

/* write_count is 0..2; read_count is 0..255. A combined transaction uses repeated START. */
int kc705_board_iic_transfer(uint8_t addr, const uint8_t *write, unsigned write_count,
                            uint8_t *read, unsigned read_count);
int kc705_board_iic_select(uint8_t mask);

#endif
