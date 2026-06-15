/*
 * Remappr SPI link v2 control-plane helpers (architecture plan §14): the
 * version handshake and the per-class credit accounting that sits on top of
 * the frame codec. Pure C; see include/remappr/spi_link.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/spi_link.h>

/* ---- version handshake ---------------------------------------------------- */

int remappr_spi_link_encode_version(uint8_t *out, size_t out_cap, uint8_t seq,
				    const struct remappr_spi_link_version *v)
{
	uint8_t pl[4];

	if (v == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	pl[0] = v->min;
	pl[1] = v->max;
	pl[2] = (uint8_t)(v->caps & 0xFFU);
	pl[3] = (uint8_t)((v->caps >> 8) & 0xFFU);

	return remappr_spi_link_encode(out, out_cap, REMAPPR_SPI_LINK_VERSION, seq,
				       0, pl, sizeof(pl));
}

int remappr_spi_link_parse_version(const struct remappr_spi_link_frame *f,
				   struct remappr_spi_link_version *v)
{
	if (f == NULL || v == NULL || f->type != REMAPPR_SPI_LINK_VERSION ||
	    f->len != 4 || f->payload == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	v->min = f->payload[0];
	v->max = f->payload[1];
	v->caps = (uint16_t)(f->payload[2] | ((uint16_t)f->payload[3] << 8));
	return REMAPPR_SPI_LINK_OK;
}

int remappr_spi_link_negotiate(const struct remappr_spi_link_version *local,
			       const struct remappr_spi_link_version *remote,
			       uint16_t *out_caps)
{
	uint8_t lo;
	uint8_t hi;

	if (local == NULL || remote == NULL) {
		return -1;
	}

	/* Highest version inside both [min,max] ranges. */
	lo = (local->min > remote->min) ? local->min : remote->min;
	hi = (local->max < remote->max) ? local->max : remote->max;
	if (lo > hi) {
		return -1; /* disjoint ranges — link held down (§36) */
	}

	if (out_caps != NULL) {
		*out_caps = (uint16_t)(local->caps & remote->caps);
	}
	return (int)hi;
}

/* ---- credit accounting ---------------------------------------------------- */

void remappr_spi_link_credits_init(struct remappr_spi_link_credits *c)
{
	if (c == NULL) {
		return;
	}
	for (int i = 0; i < REMAPPR_SPI_LINK_CLASS_COUNT; i++) {
		c->avail[i] = 0;
	}
}

void remappr_spi_link_credits_add(struct remappr_spi_link_credits *c,
				  uint8_t cls, uint16_t n)
{
	uint32_t sum;

	if (c == NULL || cls >= REMAPPR_SPI_LINK_CLASS_COUNT) {
		return;
	}
	sum = (uint32_t)c->avail[cls] + n;
	c->avail[cls] = (sum > 0xFFFFU) ? 0xFFFFU : (uint16_t)sum; /* saturate */
}

bool remappr_spi_link_credits_take(struct remappr_spi_link_credits *c,
				   uint8_t cls)
{
	if (c == NULL || cls >= REMAPPR_SPI_LINK_CLASS_COUNT || c->avail[cls] == 0) {
		return false;
	}
	c->avail[cls]--;
	return true;
}

int remappr_spi_link_encode_credits(uint8_t *out, size_t out_cap, uint8_t seq,
				    const struct remappr_spi_link_credits *c)
{
	uint8_t pl[4];
	uint16_t in;
	uint16_t ct;

	if (c == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	in = c->avail[REMAPPR_SPI_LINK_CLASS_INPUT];
	ct = c->avail[REMAPPR_SPI_LINK_CLASS_CTRL];
	pl[0] = (uint8_t)(in & 0xFFU);
	pl[1] = (uint8_t)((in >> 8) & 0xFFU);
	pl[2] = (uint8_t)(ct & 0xFFU);
	pl[3] = (uint8_t)((ct >> 8) & 0xFFU);

	return remappr_spi_link_encode(out, out_cap, REMAPPR_SPI_LINK_CREDITS, seq,
				       0, pl, sizeof(pl));
}

int remappr_spi_link_parse_credits(const struct remappr_spi_link_frame *f,
				   struct remappr_spi_link_credits *c)
{
	if (f == NULL || c == NULL || f->type != REMAPPR_SPI_LINK_CREDITS ||
	    f->len != 4 || f->payload == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	c->avail[REMAPPR_SPI_LINK_CLASS_INPUT] =
		(uint16_t)(f->payload[0] | ((uint16_t)f->payload[1] << 8));
	c->avail[REMAPPR_SPI_LINK_CLASS_CTRL] =
		(uint16_t)(f->payload[2] | ((uint16_t)f->payload[3] << 8));
	return REMAPPR_SPI_LINK_OK;
}
