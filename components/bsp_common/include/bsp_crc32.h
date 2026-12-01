/*
 * CRC32/ISO-HDLC（与 zlib、Python binascii.crc32 相同），可分段累加：
 * 首段 crc 传 0，之后传上一次的返回值。bsp_crc32(0, "123456789", 9) == 0xCBF43926
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

uint32_t bsp_crc32(uint32_t crc, const void *data, size_t len);
