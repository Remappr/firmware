/*
 * Remappr SPI link v2 frame codec (architecture plan §14): CRC-16 and the
 * {len|type|seq|flags|payload|CRC-16} encode/decode. See include/remappr/
 * spi_link.h for the wire layout. Pure C, fully bounds-checked.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/spi_link.h>

#include <string.h>

/* CRC-16/CCITT (Kermit), seed REMAPPR_SPI_LINK_CRC_SEED. Bit-for-bit identical
 * to Zephyr's crc16_ccitt() and the node-bus codec (lib/node_proto/crc.c) so a
 * frame CRC'd on the main MCU and one CRC'd on the radio MCU agree on the wire. */
uint16_t remappr_spi_link_crc16(const uint8_t *data, size_t len)
{
	uint16_t seed = REMAPPR_SPI_LINK_CRC_SEED;

	for (size_t i = 0; i < len; i++) {
		uint8_t e = (uint8_t)(seed ^ data[i]);
		uint8_t f = (uint8_t)(e ^ (e << 4));

		seed = (uint16_t)((seed >> 8) ^ ((uint16_t)f << 8) ^
				  ((uint16_t)f << 3) ^ ((uint16_t)f >> 4));
	}
	return seed;
}

int remappr_spi_link_encode(uint8_t *out, size_t out_cap, uint8_t type,
			    uint8_t seq, uint8_t flags, const uint8_t *payload,
			    size_t len)
{
	size_t total = REMAPPR_SPI_LINK_FRAME_LEN(len);
	uint16_t crc;

	if (out == NULL || (payload == NULL && len != 0)) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	if (len > REMAPPR_SPI_LINK_MAX_PAYLOAD) {
		return REMAPPR_SPI_LINK_E_LEN;
	}
	if (out_cap < total) {
		return REMAPPR_SPI_LINK_E_ARG;
	}

	out[0] = (uint8_t)(len & 0xFFU);
	out[1] = (uint8_t)((len >> 8) & 0xFFU);
	out[2] = type;
	out[3] = seq;
	out[4] = flags;
	if (len != 0) {
		memcpy(&out[REMAPPR_SPI_LINK_HDR_LEN], payload, len);
	}

	/* CRC covers the header and payload — everything but the CRC itself. */
	crc = remappr_spi_link_crc16(out, REMAPPR_SPI_LINK_HDR_LEN + len);
	out[REMAPPR_SPI_LINK_HDR_LEN + len] = (uint8_t)(crc & 0xFFU);
	out[REMAPPR_SPI_LINK_HDR_LEN + len + 1] = (uint8_t)((crc >> 8) & 0xFFU);

	return (int)total;
}

int remappr_spi_link_decode(const uint8_t *buf, size_t buf_len,
			    struct remappr_spi_link_frame *f)
{
	uint16_t len;
	uint16_t want;
	uint16_t got;
	size_t total;

	if (buf == NULL || f == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	if (buf_len < REMAPPR_SPI_LINK_HDR_LEN) {
		return REMAPPR_SPI_LINK_E_SHORT;
	}

	len = (uint16_t)(buf[0] | ((uint16_t)buf[1] << 8));
	if (len > REMAPPR_SPI_LINK_MAX_PAYLOAD) {
		return REMAPPR_SPI_LINK_E_LEN;
	}

	total = REMAPPR_SPI_LINK_FRAME_LEN(len);
	if (buf_len < total) {
		return REMAPPR_SPI_LINK_E_SHORT;
	}

	got = (uint16_t)(buf[REMAPPR_SPI_LINK_HDR_LEN + len] |
			 ((uint16_t)buf[REMAPPR_SPI_LINK_HDR_LEN + len + 1] << 8));
	want = remappr_spi_link_crc16(buf, REMAPPR_SPI_LINK_HDR_LEN + len);
	if (got != want) {
		return REMAPPR_SPI_LINK_E_CRC;
	}

	f->type = buf[2];
	f->seq = buf[3];
	f->flags = buf[4];
	f->len = len;
	f->payload = (len != 0) ? &buf[REMAPPR_SPI_LINK_HDR_LEN] : NULL;

	return (int)total;
}
