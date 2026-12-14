/*
 * Sync-beacon codec (§15/§16): hop map + per-device ACK bitmap + epoch clock.
 * Plaintext by design — see the header's trust note.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_proto.h>

#include <string.h>

int remappr_radio_beacon_encode(const struct remappr_radio_beacon *b,
				uint8_t *out, size_t out_cap)
{
	if (b == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (b->ch_count < REMAPPR_RADIO_HOP_MIN ||
	    b->ch_count > REMAPPR_RADIO_HOP_MAX) {
		return REMAPPR_RP_EINVAL;
	}
	/* Pipe 0 has no ACK bit — the bitmap covers bonded pipes 1..7 only. */
	if ((b->ack_bitmap & 0x01U) != 0U) {
		return REMAPPR_RP_EINVAL;
	}

	size_t total = 9U + b->ch_count;

	if (out_cap < total) {
		return REMAPPR_RP_ENOSPC;
	}

	out[0] = REMAPPR_RADIO_BEACON_TYPE;
	out[1] = b->flags;
	out[2] = (uint8_t)(b->epoch_us & 0xFFU);
	out[3] = (uint8_t)((b->epoch_us >> 8) & 0xFFU);
	out[4] = (uint8_t)((b->epoch_us >> 16) & 0xFFU);
	out[5] = (uint8_t)((b->epoch_us >> 24) & 0xFFU);
	out[6] = b->map_gen;
	out[7] = b->ch_count;
	memcpy(&out[8], b->channels, b->ch_count);
	out[8 + b->ch_count] = b->ack_bitmap;
	return (int)total;
}

int remappr_radio_beacon_decode(const uint8_t *in, size_t len,
				struct remappr_radio_beacon *b)
{
	if (in == NULL || b == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (len < REMAPPR_RADIO_BEACON_WIRE_MIN) {
		return REMAPPR_RP_ETOOSHORT;
	}
	if (in[0] != REMAPPR_RADIO_BEACON_TYPE) {
		return REMAPPR_RP_EBADTYPE;
	}

	uint8_t ch_count = in[7];

	if (ch_count < REMAPPR_RADIO_HOP_MIN ||
	    ch_count > REMAPPR_RADIO_HOP_MAX) {
		return REMAPPR_RP_EINVAL;
	}
	if (len < 9U + (size_t)ch_count) {
		return REMAPPR_RP_ETOOSHORT;
	}
	if (len > 9U + (size_t)ch_count) {
		return REMAPPR_RP_ETOOLONG;
	}

	b->flags = in[1];
	b->epoch_us = (uint32_t)in[2] | ((uint32_t)in[3] << 8) |
		      ((uint32_t)in[4] << 16) | ((uint32_t)in[5] << 24);
	b->map_gen = in[6];
	for (uint8_t i = 0; i < ch_count; i++) {
		if (in[8 + i] > REMAPPR_RADIO_CHANNEL_MAX) {
			return REMAPPR_RP_EINVAL; /* never adopt, hop to or store it */
		}
	}
	b->ch_count = ch_count;
	memset(b->channels, 0, sizeof(b->channels));
	memcpy(b->channels, &in[8], ch_count);

	uint8_t ack = in[8 + ch_count];

	if ((ack & 0x01U) != 0U) {
		return REMAPPR_RP_EINVAL;
	}
	b->ack_bitmap = ack;
	return REMAPPR_RP_OK;
}
