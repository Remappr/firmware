/*
 * Remappr SPI link v2 control-plane helpers (architecture plan §14): the
 * version handshake and the per-class credit accounting that sits on top of
 * the frame codec. Pure C; see lib/spi_link/include/remappr/spi_link.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/spi_link.h>

/* ---- payload serializers -------------------------------------------------- */

void remappr_spi_link_put_version(uint8_t pl[REMAPPR_SPI_LINK_VERSION_PL_LEN],
				  const struct remappr_spi_link_version *v)
{
	pl[0] = v->min;
	pl[1] = v->max;
	pl[2] = (uint8_t)(v->caps & 0xFFU);
	pl[3] = (uint8_t)((v->caps >> 8) & 0xFFU);
}

void remappr_spi_link_put_credits(uint8_t pl[REMAPPR_SPI_LINK_CREDITS_PL_LEN],
				  const struct remappr_spi_link_credits *c)
{
	uint16_t in = c->avail[REMAPPR_SPI_LINK_CLASS_INPUT];
	uint16_t ct = c->avail[REMAPPR_SPI_LINK_CLASS_CTRL];

	pl[0] = (uint8_t)(in & 0xFFU);
	pl[1] = (uint8_t)((in >> 8) & 0xFFU);
	pl[2] = (uint8_t)(ct & 0xFFU);
	pl[3] = (uint8_t)((ct >> 8) & 0xFFU);
}

void remappr_spi_link_put_short_id(uint8_t pl[REMAPPR_SPI_LINK_SHORT_ID_PL_LEN],
				   uint16_t short_id)
{
	pl[0] = (uint8_t)(short_id & 0xFFU);
	pl[1] = (uint8_t)((short_id >> 8) & 0xFFU);
}

/* ---- version handshake ---------------------------------------------------- */

int remappr_spi_link_encode_version(uint8_t *out, size_t out_cap, uint8_t seq,
				    const struct remappr_spi_link_version *v)
{
	uint8_t pl[REMAPPR_SPI_LINK_VERSION_PL_LEN];

	if (v == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	remappr_spi_link_put_version(pl, v);

	return remappr_spi_link_encode(out, out_cap, REMAPPR_SPI_LINK_VERSION, seq,
				       0, pl, sizeof(pl));
}

int remappr_spi_link_parse_version(const struct remappr_spi_link_frame *f,
				   struct remappr_spi_link_version *v)
{
	if (f == NULL || v == NULL || f->type != REMAPPR_SPI_LINK_VERSION ||
	    f->len != REMAPPR_SPI_LINK_VERSION_PL_LEN || f->payload == NULL) {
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
	uint8_t pl[REMAPPR_SPI_LINK_CREDITS_PL_LEN];

	if (c == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	remappr_spi_link_put_credits(pl, c);

	return remappr_spi_link_encode(out, out_cap, REMAPPR_SPI_LINK_CREDITS, seq,
				       0, pl, sizeof(pl));
}

int remappr_spi_link_parse_credits(const struct remappr_spi_link_frame *f,
				   struct remappr_spi_link_credits *c)
{
	if (f == NULL || c == NULL || f->type != REMAPPR_SPI_LINK_CREDITS ||
	    f->len != REMAPPR_SPI_LINK_CREDITS_PL_LEN || f->payload == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	c->avail[REMAPPR_SPI_LINK_CLASS_INPUT] =
		(uint16_t)(f->payload[0] | ((uint16_t)f->payload[1] << 8));
	c->avail[REMAPPR_SPI_LINK_CLASS_CTRL] =
		(uint16_t)(f->payload[2] | ((uint16_t)f->payload[3] << 8));
	return REMAPPR_SPI_LINK_OK;
}

/* ---- v3 read-back replies ------------------------------------------------- */

int remappr_spi_link_encode_short_id(uint8_t *out, size_t out_cap, uint8_t seq,
				     uint16_t short_id)
{
	uint8_t pl[REMAPPR_SPI_LINK_SHORT_ID_PL_LEN];

	remappr_spi_link_put_short_id(pl, short_id);

	return remappr_spi_link_encode(out, out_cap, REMAPPR_SPI_LINK_SHORT_ID, seq,
				       0, pl, sizeof(pl));
}

int remappr_spi_link_parse_short_id(const struct remappr_spi_link_frame *f,
				    uint16_t *short_id)
{
	if (f == NULL || short_id == NULL ||
	    f->type != REMAPPR_SPI_LINK_SHORT_ID ||
	    f->len != REMAPPR_SPI_LINK_SHORT_ID_PL_LEN ||
	    f->payload == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	*short_id = (uint16_t)(f->payload[0] | ((uint16_t)f->payload[1] << 8));
	return REMAPPR_SPI_LINK_OK;
}

void remappr_spi_link_put_err_counters(
	uint8_t pl[REMAPPR_SPI_LINK_ERR_COUNTERS_PL_LEN],
	const struct remappr_spi_link_err_counters *ec)
{
	pl[0] = (uint8_t)(ec->mic_fail & 0xFFU);
	pl[1] = (uint8_t)((ec->mic_fail >> 8) & 0xFFU);
	pl[2] = (uint8_t)((ec->mic_fail >> 16) & 0xFFU);
	pl[3] = (uint8_t)((ec->mic_fail >> 24) & 0xFFU);
	pl[4] = (uint8_t)(ec->tx_chan_fail & 0xFFU);
	pl[5] = (uint8_t)((ec->tx_chan_fail >> 8) & 0xFFU);
	pl[6] = (uint8_t)(ec->link_resync & 0xFFU);
	pl[7] = (uint8_t)((ec->link_resync >> 8) & 0xFFU);
}

int remappr_spi_link_encode_err_counters(uint8_t *out, size_t out_cap,
					 uint8_t seq,
					 const struct remappr_spi_link_err_counters *ec)
{
	uint8_t pl[REMAPPR_SPI_LINK_ERR_COUNTERS_PL_LEN];

	if (ec == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	remappr_spi_link_put_err_counters(pl, ec);

	return remappr_spi_link_encode(out, out_cap, REMAPPR_SPI_LINK_ERR_COUNTERS,
				       seq, 0, pl, sizeof(pl));
}

int remappr_spi_link_parse_err_counters(const struct remappr_spi_link_frame *f,
					struct remappr_spi_link_err_counters *ec)
{
	if (f == NULL || ec == NULL ||
	    f->type != REMAPPR_SPI_LINK_ERR_COUNTERS ||
	    f->len != REMAPPR_SPI_LINK_ERR_COUNTERS_PL_LEN ||
	    f->payload == NULL) {
		return REMAPPR_SPI_LINK_E_ARG;
	}
	ec->mic_fail = (uint32_t)f->payload[0] | ((uint32_t)f->payload[1] << 8) |
		       ((uint32_t)f->payload[2] << 16) |
		       ((uint32_t)f->payload[3] << 24);
	ec->tx_chan_fail =
		(uint16_t)(f->payload[4] | ((uint16_t)f->payload[5] << 8));
	ec->link_resync =
		(uint16_t)(f->payload[6] | ((uint16_t)f->payload[7] << 8));
	return REMAPPR_SPI_LINK_OK;
}
