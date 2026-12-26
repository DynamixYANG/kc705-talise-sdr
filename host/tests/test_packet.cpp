// SPDX-License-Identifier: MIT
#include <gtest/gtest.h>

#include "kc705/kc705_packet.h"

TEST(Packet, RoundTrip)
{
    uint8_t buf[64] = {};
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_TX_DATA;
    h.chan_mask = 3;
    h.format = KC705_FORMAT_SC12;
    h.flags = KC705_PKT_FLAG_SOB | KC705_PKT_FLAG_HAS_TIME;
    h.seq = 0xDEADBEEF;
    h.length = 32;
    h.timestamp = 0x0123456789ABCDEFull;
    h.credit = 4096;
    kc705_pkt_encode(buf, &h);
    // word 0: magic 0xC705, version 2, little endian
    EXPECT_EQ(buf[0], 0x02);
    EXPECT_EQ(buf[1], 0x00);
    EXPECT_EQ(buf[2], 0x05);
    EXPECT_EQ(buf[3], 0xC7);
    kc705_pkt_hdr_t d{};
    ASSERT_EQ(kc705_pkt_decode(buf, sizeof(buf), &d), 0);
    EXPECT_EQ(d.type, h.type);
    EXPECT_EQ(d.chan_mask, 3);
    EXPECT_EQ(d.format, KC705_FORMAT_SC12);
    EXPECT_EQ(d.flags, h.flags);
    EXPECT_EQ(d.seq, h.seq);
    EXPECT_EQ(d.length, 32u);
    EXPECT_EQ(d.timestamp, h.timestamp);
    EXPECT_EQ(d.credit, 4096u);
    EXPECT_EQ(kc705_get32(buf + 28), 0u);
}

TEST(Packet, Rejects)
{
    uint8_t buf[64] = {};
    kc705_pkt_hdr_t h{};
    h.length = 16;
    kc705_pkt_encode(buf, &h);
    kc705_pkt_hdr_t d;
    EXPECT_EQ(kc705_pkt_decode(buf, 40, &d), -3); // payload truncated
    EXPECT_EQ(kc705_pkt_decode(buf, 20, &d), -3); // header truncated
    buf[3] = 0x00;
    EXPECT_EQ(kc705_pkt_decode(buf, 64, &d), -1);
    kc705_pkt_encode(buf, &h);
    buf[0] = 1; // header version 1 (old FPGA / old tool): refused
    EXPECT_EQ(kc705_pkt_decode(buf, 64, &d), -2);
    h.length = 8;
    kc705_pkt_encode(buf, &h);
    EXPECT_EQ(kc705_pkt_decode(buf, 64, &d), -4);
}

TEST(Packet, HeaderIs32Bytes) { EXPECT_EQ(KC705_PKT_HDR_BYTES, 32u); }

// header v2 (T19): ORx data packet with source, stream_id, stride, epoch and lost; the hex bytes are the test vector
TEST(Packet, V2OrxDataFields)
{
    uint8_t buf[64] = {};
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_ORX_DATA;
    h.chan_mask = 3;
    h.format = KC705_FORMAT_SC16;
    h.flags = KC705_PKT_FLAG_SOB | KC705_PKT_FLAG_DISCONT;
    h.source = 1;
    h.stream_id = 0;
    h.seq = 7;
    h.length = 32;
    h.timestamp = 0x1000;
    h.stride = 4;
    h.epoch = 0x0102;
    h.lost = 0x00000300;
    kc705_pkt_encode(buf, &h);
    const uint8_t want[32] = {0x02, 0x00, 0x05, 0xC7,  // magic C705, version 2
                              0x30, 0x00, 0x09, 0x01,  // type 0, chan_mask 3, fmt 0 | SOB, DISCONT | source 1
                              0x07, 0x00, 0x00, 0x00,  // seq
                              0x20, 0x00, 0x00, 0x00,  // length
                              0x00, 0x10, 0x00, 0x00,  // timestamp lo
                              0x00, 0x00, 0x00, 0x00,  // timestamp hi
                              0x04, 0x00, 0x02, 0x01,  // word 6: stride 4, epoch 0x0102
                              0x00, 0x03, 0x00, 0x00}; // word 7: lost 0x300
    EXPECT_EQ(memcmp(buf, want, 32), 0);
    kc705_pkt_hdr_t d{};
    ASSERT_EQ(kc705_pkt_decode(buf, sizeof(buf), &d), 0);
    EXPECT_EQ(d.source, 1);
    EXPECT_EQ(d.stream_id, 0);
    EXPECT_EQ(d.stride, 4);
    EXPECT_EQ(d.epoch, 0x0102);
    EXPECT_EQ(d.lost, 0x300u);
    EXPECT_EQ(d.credit, 0u);
    EXPECT_EQ(d.flags, h.flags);
}

TEST(Packet, V2CreditKeepsWord6AsCredit)
{
    uint8_t buf[32] = {};
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_TX_CREDIT;
    h.credit = 0x00123456;
    h.stride = 9; // ignored for non-ORx packets
    h.lost = 5;
    kc705_pkt_encode(buf, &h);
    EXPECT_EQ(kc705_get32(buf + 24), 0x00123456u);
    EXPECT_EQ(kc705_get32(buf + 28), 0u);
    kc705_pkt_hdr_t d{};
    ASSERT_EQ(kc705_pkt_decode(buf, sizeof(buf), &d), 0);
    EXPECT_EQ(d.credit, 0x00123456u);
    EXPECT_EQ(d.stride, 0);
    EXPECT_EQ(d.lost, 0u);
}

static void words(const uint8_t *b, uint32_t w[8]) { for (int i = 0; i < 8; i++) w[i] = kc705_get32(b + 4 * i); }

// test vectors from docs/protocol.md (RTL thread, version 2): the host must produce and parse the same bytes
TEST(Packet, ProtocolVectors)
{
    // ORx data, Rx source, 1 slot, lost 8
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_ORX_DATA;
    h.chan_mask = 1;
    h.flags = KC705_PKT_FLAG_HAS_TIME | KC705_PKT_FLAG_DISCONT;
    h.source = 1;
    h.seq = 5;
    h.length = 0x1000;
    h.timestamp = 0x0000000123456789ull;
    h.stride = 2;
    h.epoch = 3;
    h.lost = 8;
    uint8_t b[32 + 0x1000] = {};
    kc705_pkt_encode(b, &h);
    uint32_t w[8];
    words(b, w);
    const uint32_t v1[8] = {0xC7050002, 0x010C0010, 5, 0x1000, 0x23456789, 1, 0x00030002, 8};
    for (int i = 0; i < 8; i++) EXPECT_EQ(w[i], v1[i]) << i;
    kc705_pkt_hdr_t d{};
    ASSERT_EQ(kc705_pkt_decode(b, sizeof(b), &d), 0);
    EXPECT_EQ(d.source, 1);
    EXPECT_EQ(d.orx_input, 0);
    EXPECT_EQ(d.lost, 8u);
    // TX_CREDIT, 65536 free bytes, seq 7
    kc705_pkt_hdr_t c{};
    c.type = KC705_PKT_TYPE_TX_CREDIT;
    c.seq = 7;
    c.credit = 0x10000;
    kc705_pkt_encode(b, &c);
    words(b, w);
    const uint32_t v2[8] = {0xC7050002, 2, 7, 0, 0, 0, 0x00010000, 0};
    for (int i = 0; i < 8; i++) EXPECT_EQ(w[i], v2[i]) << i;
    // Tx data, 2 slots, first packet, 1024 bytes
    kc705_pkt_hdr_t t{};
    t.type = KC705_PKT_TYPE_TX_DATA;
    t.chan_mask = 3;
    t.flags = KC705_PKT_FLAG_SOB;
    t.length = 1024;
    kc705_pkt_encode(b, &t);
    words(b, w);
    const uint32_t v3[8] = {0xC7050002, 0x00010031, 0, 0x400, 0, 0, 0, 0};
    for (int i = 0; i < 8; i++) EXPECT_EQ(w[i], v3[i]) << i;
}

// ORx input (ORX.INPUT latched at stream start) sits in word 1 bits 31:28, ORx data packets only
TEST(Packet, OrxInputField)
{
    uint8_t b[32] = {};
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_ORX_DATA;
    h.chan_mask = 1;
    h.orx_input = 1;
    kc705_pkt_encode(b, &h);
    EXPECT_EQ(kc705_get32(b + 4) >> 28, 1u);
    kc705_pkt_hdr_t d{};
    ASSERT_EQ(kc705_pkt_decode(b, sizeof(b), &d), 0);
    EXPECT_EQ(d.orx_input, 1);
    h.type = KC705_PKT_TYPE_TX_DATA;
    kc705_pkt_encode(b, &h);
    EXPECT_EQ(kc705_get32(b + 4) >> 28, 0u);
}

// protocol.md vector: ORx data, ORx2 input, first packet of the stream (SOB, HAS_TIME, epoch 1, stride 1)
TEST(Packet, ProtocolVectorOrx2FirstPacket)
{
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_ORX_DATA;
    h.chan_mask = 1;
    h.flags = KC705_PKT_FLAG_SOB | KC705_PKT_FLAG_HAS_TIME;
    h.orx_input = 1;
    h.length = 0x1000;
    h.timestamp = 0x1000;
    h.stride = 1;
    h.epoch = 1;
    uint8_t b[32 + 0x1000] = {};
    kc705_pkt_encode(b, &h);
    uint32_t w[8];
    words(b, w);
    const uint32_t v[8] = {0xC7050002, 0x10050010, 0, 0x1000, 0x1000, 0, 0x00010001, 0};
    for (int i = 0; i < 8; i++) EXPECT_EQ(w[i], v[i]) << i;
    kc705_pkt_hdr_t d{};
    ASSERT_EQ(kc705_pkt_decode(b, sizeof(b), &d), 0);
    EXPECT_EQ(d.orx_input, 1);
    EXPECT_EQ(d.source, 0);
    EXPECT_EQ(d.epoch, 1);
    EXPECT_EQ(d.stride, 1);
}
