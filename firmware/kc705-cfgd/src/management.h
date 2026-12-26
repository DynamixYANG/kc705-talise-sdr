// SPDX-License-Identifier: MIT
/* Config Tool interface contract v1.1, §2.2. */
#ifndef KC705_MANAGEMENT_H
#define KC705_MANAGEMENT_H

#define KC705_CONTRACT_VERSION 0x00020000u
#define KC705_SYS_CONTRACT_VERSION_OFFSET 0x0038u
#define KC705_SYS_FW_FEATURES_OFFSET 0x003Cu

#define KC705_FW_CHIP_INFO   (1u << 0)
#define KC705_FW_RADIO_ONOFF (1u << 1)
#define KC705_FW_CHAN_ENABLE (1u << 2)
#define KC705_FW_ORX_LO_SRC (1u << 3)
#define KC705_FW_LO_RETUNE  (1u << 4)
#define KC705_FW_TX_DDS      (1u << 6)
#define KC705_FW_CAL_ABORT   (1u << 8)
#define KC705_FW_JESD_CFG    (1u << 9)
#define KC705_FW_SPI_RAW     (1u << 13)
#define KC705_FW_AD9528_RPC  (1u << 14)
#define KC705_FW_I2C        (1u << 15)
#define KC705_FW_RX_API     (1u << 18)
#define KC705_FW_INIT_LOG   (1u << 19)

#define KC705_FW_MCS_STATUS (1u << 21)
#define KC705_FW_GTX_DRIVE  (1u << 22)
#define KC705_FW_DC_OFFSET  (1u << 23)
#define KC705_FW_TRACK_BATCH (1u << 24)
#define KC705_FW_EXT_LOL_RESET (1u << 25)
#define KC705_FW_DAC_FULL_SCALE (1u << 26)
#define KC705_FW_PA_MEASURE (1u << 27)
#define KC705_FW_ATTEN_MODE (1u << 28)
#define KC705_FW_EYESCAN    (1u << 29)
#define KC705_FW_TX_NCO (1u << 5)
#define KC705_FW_JESD_PRBS  (1u << 10)
#define KC705_FW_FRAMER_TEST (1u << 11)
#define KC705_FW_AUXADC      (1u << 12)

#define KC705_FW_TX_POWER   (1u << 30)
#define KC705_TX_SRC_DDS 0u
#define KC705_TX_SRC_DMA 2u

#endif
