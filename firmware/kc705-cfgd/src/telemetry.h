// SPDX-License-Identifier: MIT
/* Board telemetry for the MON block (interface contract §1.5): FPGA XADC, the three UCD9248 power
 * controllers on PMBus, and the radio values the firmware already holds. MicroBlaze only. */
#ifndef KC705_TELEMETRY_H
#define KC705_TELEMETRY_H

#include <stdint.h>

#include "radio_talise.h"
#include "rpc_server.h"

/* reads SYS.FEATURES / CAPS, sets up the IIC core and returns the CAPS_GET fw_features bits to publish */
uint32_t telemetry_init(void);
/* call from the main loop (never from inside a Talise call); does at most one PMBus rail per call */
void telemetry_poll(const kc705_rpc_server_t *srv, const kc705_radio_talise_t *radio);
/* rail table for PMBUS_RAILS; *n = 0 without PMBus */
const kc705_rail_t *telemetry_rails(unsigned *n);

#endif
