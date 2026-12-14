/*
 * Remappr node-bus wire codec — INPUT_EVENT / CONTROL (de)serialization and the
 * shared framing pipeline (see lib/node_proto/include/remappr/node_proto.h, §12). Pure C, every
 * field read/written by hand (never a struct cast), fully bounds-checked.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_proto.h>
#include <remappr/byte_order.h>

/* INPUT_EVENT byte 0 bit layout: kind[7:4] | pressed[3] | seq[2:0]. */
#define IE_KIND_SHIFT 4
#define IE_KIND_MASK  0x0FU
#define IE_PRESS_BIT  0x08U
#define IE_SEQ_MASK   0x07U

/* ==========================================================================
 * INPUT_EVENT
 * ========================================================================== */

int remappr_input_event_encode(const struct remappr_input_event *ev,
			       uint8_t out[REMAPPR_INPUT_EVENT_LEN])
{
	if (ev == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (ev->kind > IE_KIND_MASK || ev->seq > IE_SEQ_MASK) {
		return REMAPPR_NP_EINVAL;
	}

	out[0] = (uint8_t)(((ev->kind & IE_KIND_MASK) << IE_KIND_SHIFT) |
			   (ev->pressed ? IE_PRESS_BIT : 0U) |
			   (ev->seq & IE_SEQ_MASK));
	out[1] = ev->src;
	wr_u16(&out[2], ev->input_id);
	wr_u16(&out[4], ev->timestamp);

	return REMAPPR_NP_OK;
}

int remappr_input_event_decode(const uint8_t in[REMAPPR_INPUT_EVENT_LEN],
			       struct remappr_input_event *ev)
{
	if (in == NULL || ev == NULL) {
		return REMAPPR_NP_EINVAL;
	}

	ev->kind      = (uint8_t)((in[0] >> IE_KIND_SHIFT) & IE_KIND_MASK);
	ev->pressed   = (in[0] & IE_PRESS_BIT) != 0U;
	ev->seq       = (uint8_t)(in[0] & IE_SEQ_MASK);
	ev->src       = in[1];
	ev->input_id  = rd_u16(&in[2]);
	ev->timestamp = rd_u16(&in[4]);

	return REMAPPR_NP_OK;
}

/* pattern-check: skip pure arithmetic helper on the wire timestamp field */
uint32_t remappr_input_event_age_us(uint16_t ts16, uint32_t root_now_us)
{
	if (ts16 == 0U) {
		return 0U;
	}
	/* Root "now" in 16 µs ticks, low 16 bits — the stamp's own units. The
	 * 16-bit unsigned subtraction below yields the elapsed ticks, wrap-safe for
	 * any true age in the lower half of the range. The upper half is a stamp
	 * just ahead of a slightly-off synced clock: the event is brand new, not a
	 * second old. */
	uint16_t now16 = (uint16_t)((root_now_us / 16U) & 0xFFFFU);
	uint16_t age16 = (uint16_t)(now16 - ts16);

	if ((uint32_t)age16 * 16U >= REMAPPR_INPUT_EVENT_AGE_MAX_US) {
		return 0U;
	}
	return (uint32_t)age16 * 16U;
}

int remappr_input_event_frame(const struct remappr_input_event *ev,
			      uint8_t *out, size_t out_cap)
{
	uint8_t rec[REMAPPR_INPUT_EVENT_LEN + 1];
	int rc;

	if (out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (out_cap < REMAPPR_INPUT_EVENT_FRAME_MAX) {
		return REMAPPR_NP_ENOSPC;
	}

	rc = remappr_input_event_encode(ev, rec);
	if (rc != REMAPPR_NP_OK) {
		return rc;
	}
	rec[REMAPPR_INPUT_EVENT_LEN] =
		remappr_crc8_ccitt(rec, REMAPPR_INPUT_EVENT_LEN);

	/* Reserve one byte for the trailing delimiter. */
	rc = remappr_cobs_encode(rec, sizeof(rec), out, out_cap - 1);
	if (rc < 0) {
		return rc;
	}
	out[rc] = REMAPPR_FRAME_DELIMITER;

	return rc + 1;
}

int remappr_input_event_deframe(const uint8_t *frame, size_t len,
				struct remappr_input_event *ev)
{
	uint8_t rec[REMAPPR_INPUT_EVENT_LEN + 1];
	int dec;

	if (frame == NULL || ev == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	/* Tolerate an included trailing delimiter. */
	if (len > 0 && frame[len - 1] == REMAPPR_FRAME_DELIMITER) {
		len--;
	}
	if (len == 0) {
		return REMAPPR_NP_EBADFRAME;
	}

	dec = remappr_cobs_decode(frame, len, rec, sizeof(rec));
	if (dec < 0) {
		return dec;
	}
	if (dec != (int)sizeof(rec)) {
		return REMAPPR_NP_ETOOSHORT;
	}
	if (rec[REMAPPR_INPUT_EVENT_LEN] !=
	    remappr_crc8_ccitt(rec, REMAPPR_INPUT_EVENT_LEN)) {
		return REMAPPR_NP_ECRC;
	}

	return remappr_input_event_decode(rec, ev);
}

/* ==========================================================================
 * CONTROL
 * ========================================================================== */

int remappr_ctrl_header_encode(const struct remappr_ctrl_header *h,
			       uint8_t out[REMAPPR_CTRL_HEADER_LEN])
{
	if (h == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (h->len > REMAPPR_CTRL_MAX_PAYLOAD) {
		return REMAPPR_NP_ETOOLONG;
	}

	wr_u16(&out[0], h->len);
	out[2] = h->type;
	out[3] = h->flags;
	wr_u16(&out[4], h->src);
	wr_u16(&out[6], h->dst);
	out[8] = h->seq;
	out[9] = (uint8_t)(h->hop_limit & 0x0FU);
	wr_u32(&out[10], h->timestamp);

	return REMAPPR_NP_OK;
}

int remappr_ctrl_header_decode(const uint8_t in[REMAPPR_CTRL_HEADER_LEN],
			       struct remappr_ctrl_header *h)
{
	if (in == NULL || h == NULL) {
		return REMAPPR_NP_EINVAL;
	}

	h->len       = rd_u16(&in[0]);
	h->type      = in[2];
	h->flags     = in[3];
	h->src       = rd_u16(&in[4]);
	h->dst       = rd_u16(&in[6]);
	h->seq       = in[8];
	h->hop_limit = (uint8_t)(in[9] & 0x0FU);
	h->timestamp = rd_u32(&in[10]);

	if (h->len > REMAPPR_CTRL_MAX_PAYLOAD) {
		return REMAPPR_NP_ETOOLONG;
	}
	return REMAPPR_NP_OK;
}

int remappr_ctrl_frame(const struct remappr_ctrl_header *h,
		       const uint8_t *payload, uint8_t *out, size_t out_cap)
{
	uint8_t rec[REMAPPR_CTRL_RECORD_MAX];
	size_t reclen;
	uint16_t crc;
	int rc;

	if (h == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (h->len > REMAPPR_CTRL_MAX_PAYLOAD) {
		return REMAPPR_NP_ETOOLONG;
	}
	if (h->len > 0 && payload == NULL) {
		return REMAPPR_NP_EINVAL;
	}

	rc = remappr_ctrl_header_encode(h, rec);
	if (rc != REMAPPR_NP_OK) {
		return rc;
	}
	for (size_t i = 0; i < h->len; i++) {
		rec[REMAPPR_CTRL_HEADER_LEN + i] = payload[i];
	}
	reclen = (size_t)REMAPPR_CTRL_HEADER_LEN + h->len;

	crc = remappr_crc16_ccitt(rec, reclen);
	wr_u16(&rec[reclen], crc);
	reclen += 2;

	if (out_cap < remappr_cobs_max_encoded_len(reclen) + 1) {
		return REMAPPR_NP_ENOSPC;
	}
	rc = remappr_cobs_encode(rec, reclen, out, out_cap - 1);
	if (rc < 0) {
		return rc;
	}
	out[rc] = REMAPPR_FRAME_DELIMITER;

	return rc + 1;
}

int remappr_ctrl_parse_record(const uint8_t *rec, size_t len,
			      struct remappr_ctrl_header *h,
			      const uint8_t **out_payload)
{
	int hrc;
	size_t reclen;
	uint16_t crc_calc, crc_wire;

	if (rec == NULL || h == NULL || out_payload == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	/* Need at least a header and the CRC-16 trailer. */
	if (len < REMAPPR_CTRL_HEADER_LEN + 2) {
		return REMAPPR_NP_ETOOSHORT;
	}

	hrc = remappr_ctrl_header_decode(rec, h);
	if (hrc != REMAPPR_NP_OK) {
		return hrc;
	}

	/* The header's declared payload length must account for the whole framed
	 * record exactly: header || payload(len) || CRC-16. */
	reclen = (size_t)REMAPPR_CTRL_HEADER_LEN + h->len;
	if (len != reclen + 2) {
		return REMAPPR_NP_EBADFRAME;
	}

	crc_wire = rd_u16(&rec[reclen]);
	crc_calc = remappr_crc16_ccitt(rec, reclen);
	if (crc_wire != crc_calc) {
		return REMAPPR_NP_ECRC;
	}

	*out_payload = (h->len > 0) ? &rec[REMAPPR_CTRL_HEADER_LEN] : NULL;

	return REMAPPR_NP_OK;
}

int remappr_ctrl_deframe(const uint8_t *frame, size_t len,
			 uint8_t *scratch, size_t scratch_cap,
			 struct remappr_ctrl_header *h,
			 const uint8_t **out_payload)
{
	int dec;

	if (frame == NULL || scratch == NULL || h == NULL || out_payload == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len > 0 && frame[len - 1] == REMAPPR_FRAME_DELIMITER) {
		len--;
	}
	if (len == 0) {
		return REMAPPR_NP_EBADFRAME;
	}

	dec = remappr_cobs_decode(frame, len, scratch, scratch_cap);
	if (dec < 0) {
		return dec;
	}

	return remappr_ctrl_parse_record(scratch, (size_t)dec, h, out_payload);
}
