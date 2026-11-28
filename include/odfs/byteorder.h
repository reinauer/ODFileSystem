/*
 * byteorder.h - load and store little- and big-endian fields
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * On-disc and SCSI structures put their fields at any byte offset, so
 * these take a byte pointer and make no assumption about alignment.
 *
 * ODFS_M68K_UNALIGNED_OK says the CPU allows word and long accesses at
 * odd addresses (68020 and later); the Makefile sets it for the 68020
 * build only. GCC keeps to aligned accesses on every m68k and would
 * assemble such a value byte by byte, so the loads below use one move
 * where they may. GCC's own __mc680x0__ macros cannot decide this: they
 * follow -mtune, not -m.
 */

#ifndef ODFS_BYTEORDER_H
#define ODFS_BYTEORDER_H

#include <stdint.h>

/* ---- loads ---- */

#if defined(ODFS_M68K_UNALIGNED_OK)
static inline uint16_t odfs_load16_(const uint8_t *p)
{
    uint16_t v;

    __asm__("move.w %1,%0" : "=d" (v) : "m" (*(const uint8_t (*)[2])p));
    return v;
}

static inline uint32_t odfs_load32_(const uint8_t *p)
{
    uint32_t v;

    __asm__("move.l %1,%0" : "=d" (v) : "m" (*(const uint8_t (*)[4])p));
    return v;
}
#endif

static inline uint16_t odfs_le16(const uint8_t *p)
{
#if defined(ODFS_M68K_UNALIGNED_OK)
    return __builtin_bswap16(odfs_load16_(p));
#else
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
#endif
}

static inline uint32_t odfs_le32(const uint8_t *p)
{
#if defined(ODFS_M68K_UNALIGNED_OK)
    return __builtin_bswap32(odfs_load32_(p));
#else
    return (uint32_t)p[0]         | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
#endif
}

static inline uint64_t odfs_le64(const uint8_t *p)
{
    return (uint64_t)odfs_le32(p) | ((uint64_t)odfs_le32(p + 4) << 32);
}

static inline uint16_t odfs_be16(const uint8_t *p)
{
#if defined(ODFS_M68K_UNALIGNED_OK)
    return odfs_load16_(p);
#else
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
#endif
}

static inline uint32_t odfs_be32(const uint8_t *p)
{
#if defined(ODFS_M68K_UNALIGNED_OK)
    return odfs_load32_(p);
#else
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | p[3];
#endif
}

static inline uint64_t odfs_be64(const uint8_t *p)
{
    return ((uint64_t)odfs_be32(p) << 32) | odfs_be32(p + 4);
}

/* ---- stores ---- */

static inline void odfs_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static inline void odfs_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline void odfs_put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static inline void odfs_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

#endif /* ODFS_BYTEORDER_H */
