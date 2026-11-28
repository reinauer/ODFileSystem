/*
 * test_byteorder.c — tests for the byte-order loads and stores
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "odfs/byteorder.h"
#include "test_harness.h"

#include <string.h>

static const uint8_t seq[] = {
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09
};

TEST(byteorder_le)
{
    ASSERT_EQ(odfs_le16(seq), 0x0201);
    ASSERT_EQ(odfs_le32(seq), 0x04030201);
    ASSERT(odfs_le64(seq) == 0x0807060504030201ull);
}

TEST(byteorder_be)
{
    ASSERT_EQ(odfs_be16(seq), 0x0102);
    ASSERT_EQ(odfs_be32(seq), 0x01020304);
    ASSERT(odfs_be64(seq) == 0x0102030405060708ull);
}

/* fields sit at odd offsets in Rock Ridge and SCSI replies */
TEST(byteorder_odd_address)
{
    ASSERT_EQ(odfs_le16(seq + 1), 0x0302);
    ASSERT_EQ(odfs_le32(seq + 1), 0x05040302);
    ASSERT(odfs_le64(seq + 1) == 0x0908070605040302ull);
    ASSERT_EQ(odfs_be16(seq + 1), 0x0203);
    ASSERT_EQ(odfs_be32(seq + 1), 0x02030405);
    ASSERT(odfs_be64(seq + 1) == 0x0203040506070809ull);
}

TEST(byteorder_all_ones)
{
    static const uint8_t ff[8] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    ASSERT_EQ(odfs_le16(ff), 0xFFFF);
    ASSERT(odfs_le32(ff) == 0xFFFFFFFFu);
    ASSERT(odfs_be32(ff) == 0xFFFFFFFFu);
    ASSERT(odfs_le64(ff) == ~0ull);
}

/* an ECMA-119 both-byte-order field: the little-endian half comes first */
TEST(byteorder_both_byte_field)
{
    static const uint8_t f[8] = { 0x78, 0x56, 0x34, 0x12,
                                  0x12, 0x34, 0x56, 0x78 };

    ASSERT_EQ(odfs_le32(f), 0x12345678);
    ASSERT_EQ(odfs_be32(f + 4), 0x12345678);
}

TEST(byteorder_stores)
{
    uint8_t b[5];

    memset(b, 0xAA, sizeof(b));
    odfs_put_le16(b + 1, 0x1234);
    ASSERT_EQ(b[0], 0xAA);
    ASSERT_EQ(b[1], 0x34);
    ASSERT_EQ(b[2], 0x12);
    ASSERT_EQ(b[3], 0xAA);

    odfs_put_be16(b + 1, 0x1234);
    ASSERT_EQ(b[1], 0x12);
    ASSERT_EQ(b[2], 0x34);

    odfs_put_le32(b + 1, 0x12345678);
    ASSERT_EQ(odfs_le32(b + 1), 0x12345678);
    ASSERT_EQ(b[1], 0x78);
    ASSERT_EQ(b[4], 0x12);
    ASSERT_EQ(b[0], 0xAA);

    odfs_put_be32(b + 1, 0x12345678);
    ASSERT_EQ(odfs_be32(b + 1), 0x12345678);
    ASSERT_EQ(b[1], 0x12);
    ASSERT_EQ(b[4], 0x78);
}

TEST_MAIN()
