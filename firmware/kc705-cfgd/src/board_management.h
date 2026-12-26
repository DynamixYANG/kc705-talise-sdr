// SPDX-License-Identifier: MIT
#ifndef KC705_BOARD_MANAGEMENT_H
#define KC705_BOARD_MANAGEMENT_H

#include <stdint.h>

#include "ad9528.h"

int kc705_board_management_rpc(uint16_t op, const uint32_t *args, uint32_t count,
                               uint32_t *reply, uint32_t *reply_count);
int kc705_clock_apply_begin(void *ctx, uint32_t flags);
void kc705_clock_apply_finish(void *ctx, int success);
int kc705_clock_setup(const struct ad9528_cfg *cfg);
int kc705_si5324_start(void);
int kc705_si5324_locked(void);

#endif
