// Small CRC-32 (IEEE 802.3 polynomial, same result as zlib's crc32): used for
// printer UUID tags and the dry-run test page checksum in print_job.c.
#pragma once

#include <stddef.h>
#include <stdint.h>

static inline uint32_t crc32_calc(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
