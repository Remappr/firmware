/*
 * Remappr SPI link v2 frame codec (architecture plan §14): CRC-16 and the
 * {len|type|seq|flags|payload|CRC-16} encode/decode. See <remappr/spi_link.h>
 * for the wire layout. Pure C, fully bounds-checked.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/spi_link.h>
#include <remappr/crc.h>

#include <string.h>

/* The seed this codec documents must equal the shared CRC-16's seed, else a
 * frame CRC'd on the main MCU and one CRC'd on the radio MCU would disagree. */
_Static_assert(REMAPPR_SPI_LINK_CRC_SEED == REMAPPR_CRC16_SEED,
	       "SPI link CRC-16 seed must match the shared remappr_crc16_ccitt seed");

/* CRC-16/CCITT (Kermit) over the frame. A thin wrapper over the shared
 * remappr_crc16_ccitt() (lib/crc) — kept as a named function because it is part
 * of the public spi_link API (lib/spi_link/include/remappr/spi_link.h). */
uint16_t remappr_spi_link_crc16(const uint8_t *data, size_t len)
{
	return remappr_crc16_ccitt(data, len);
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
