/*
 * CRC helpers shared by the device payload and the host tool.
 *
 * crc16: CCITT/XMODEM (poly 0x1021, init 0x0000, MSB-first) over the header.
 * crc32: IEEE 802.3 (poly 0xEDB88320 reflected, init/xor 0xFFFFFFFF) over the
 *        payload. Bitwise implementations keep the device footprint small; the
 *        host uses the same code so results match exactly.
 */
#ifndef __DA_CRC_H__
#define __DA_CRC_H__

#ifdef __DA_PAYLOAD__
#include "types.h"
#else
#include <stdint.h>
#include <stddef.h>
#endif

static inline uint16_t da_crc16(const void *data, uint32_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint16_t crc = 0;
	uint32_t i;
	int b;

	for (i = 0; i < len; i++) {
		crc ^= (uint16_t)p[i] << 8;
		for (b = 0; b < 8; b++)
			crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
					     : (uint16_t)(crc << 1);
	}
	return crc;
}

static inline uint32_t da_crc32(const void *data, uint32_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = 0xFFFFFFFFu;
	uint32_t i;
	int b;

	for (i = 0; i < len; i++) {
		crc ^= p[i];
		for (b = 0; b < 8; b++)
			crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
	}
	return crc ^ 0xFFFFFFFFu;
}

#endif /* __DA_CRC_H__ */
