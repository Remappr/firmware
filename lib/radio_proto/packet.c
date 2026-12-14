/*
 * Uplink packet layout + typed payload codecs (§15). Byte-exact, bounds-
 * checked, no allocation. MIC bytes are laid out zeroed here and filled by
 * the §17 session layer (M7.2).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_proto.h>

#include <string.h>

/* Fixed payload length for a report type, or -1 for variable, or
 * REMAPPR_RP_EBADTYPE. */
static int fixed_payload_len(uint8_t report)
{
	switch (report) {
	case REMAPPR_RADIO_REPORT_KBD_STATE:
		return REMAPPR_RADIO_KBD_PAYLOAD + REMAPPR_RADIO_PEER_AGE_LEN;
	case REMAPPR_RADIO_REPORT_MOUSE:
		return REMAPPR_RADIO_MOUSE_PAYLOAD + REMAPPR_RADIO_PEER_AGE_LEN;
	case REMAPPR_RADIO_REPORT_CONSUMER:
		return REMAPPR_RADIO_CONSUMER_PAYLOAD + REMAPPR_RADIO_PEER_AGE_LEN;
	case REMAPPR_RADIO_REPORT_SYSTEM:
		return REMAPPR_RADIO_SYSTEM_PAYLOAD + REMAPPR_RADIO_PEER_AGE_LEN;
	case REMAPPR_RADIO_REPORT_CHAN_FAIL:
		return REMAPPR_RADIO_CHAN_FAIL_PAYLOAD;
	case REMAPPR_RADIO_REPORT_ROLE:
		return REMAPPR_RADIO_ROLE_PAYLOAD;
	case REMAPPR_RADIO_REPORT_BATTERY:
		return REMAPPR_RADIO_BATTERY_PAYLOAD;
	case REMAPPR_RADIO_REPORT_GAMEPAD:
		return REMAPPR_RADIO_GAMEPAD_PAYLOAD;
	case REMAPPR_RADIO_REPORT_KBD_EXT:
		return REMAPPR_RADIO_KBD_EXT_PAYLOAD + REMAPPR_RADIO_PEER_AGE_LEN;
#if defined(CONFIG_REMAPPR_PEER_LINK)
	case REMAPPR_RADIO_REPORT_POLL:
		return REMAPPR_RADIO_POLL_PAYLOAD;
#endif
	case REMAPPR_RADIO_REPORT_REVOKE:
		return 0; /* sealed empty payload: the report type + MIC is the signal */
	case REMAPPR_RADIO_REPORT_CTRL:
	case REMAPPR_RADIO_REPORT_PAIR:
		return -1;
	default:
		return REMAPPR_RP_EBADTYPE;
	}
}

static int variable_payload_cap(uint8_t report)
{
	return (report == REMAPPR_RADIO_REPORT_CTRL) ? REMAPPR_RADIO_CTRL_MAX
						     : REMAPPR_RADIO_PAIR_MAX;
}

int remappr_radio_mic_len(uint8_t report)
{
	switch (report) {
	case REMAPPR_RADIO_REPORT_KBD_STATE:
	case REMAPPR_RADIO_REPORT_MOUSE:
	case REMAPPR_RADIO_REPORT_CONSUMER:
	case REMAPPR_RADIO_REPORT_SYSTEM:
	case REMAPPR_RADIO_REPORT_CHAN_FAIL:
	case REMAPPR_RADIO_REPORT_ROLE:
	case REMAPPR_RADIO_REPORT_BATTERY:
	case REMAPPR_RADIO_REPORT_GAMEPAD:
	case REMAPPR_RADIO_REPORT_KBD_EXT:
#if defined(CONFIG_REMAPPR_PEER_LINK)
	case REMAPPR_RADIO_REPORT_POLL:
#endif
		return REMAPPR_RADIO_MIC_INPUT;
	case REMAPPR_RADIO_REPORT_CTRL:
	case REMAPPR_RADIO_REPORT_REVOKE:
		return REMAPPR_RADIO_MIC_CTRL;
	case REMAPPR_RADIO_REPORT_PAIR:
		return REMAPPR_RADIO_MIC_PAIR;
	default:
		return REMAPPR_RP_EBADTYPE;
	}
}

int remappr_radio_parse(const uint8_t *pkt, size_t len,
			struct remappr_radio_view *view)
{
	if (pkt == NULL || view == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (len < REMAPPR_RADIO_HDR_LEN) {
		return REMAPPR_RP_ETOOSHORT;
	}

	uint8_t report = pkt[0];
	int mic = remappr_radio_mic_len(report);

	if (mic < 0 || report == REMAPPR_RADIO_REPORT_NONE) {
		return REMAPPR_RP_EBADTYPE;
	}
	if (len < REMAPPR_RADIO_HDR_LEN + (size_t)mic) {
		return REMAPPR_RP_ETOOSHORT;
	}

	size_t payload_len = len - REMAPPR_RADIO_HDR_LEN - (size_t)mic;
	int fixed = fixed_payload_len(report);

	if (report == REMAPPR_RADIO_REPORT_BATTERY &&
	    payload_len == REMAPPR_RADIO_BATTERY_PAYLOAD_MIN) {
		/* The older one-byte battery report (charge, no flags). */
	} else if (fixed >= 0) {
		if (payload_len < (size_t)fixed) {
			return REMAPPR_RP_ETOOSHORT;
		}
		if (payload_len > (size_t)fixed) {
			return REMAPPR_RP_ETOOLONG;
		}
	} else if (payload_len > (size_t)variable_payload_cap(report)) {
		return REMAPPR_RP_ETOOLONG;
	}

	view->report = report;
	view->seq = pkt[1];
	view->payload_off = REMAPPR_RADIO_HDR_LEN;
	view->payload_len = (uint16_t)payload_len;
	view->mic_off = (uint16_t)(REMAPPR_RADIO_HDR_LEN + payload_len);
	return REMAPPR_RP_OK;
}

int remappr_radio_build(uint8_t report, uint8_t seq,
			const uint8_t *payload, size_t payload_len,
			uint8_t *out, size_t out_cap,
			struct remappr_radio_view *view)
{
	if (out == NULL || (payload == NULL && payload_len > 0)) {
		return REMAPPR_RP_EINVAL;
	}

	int mic = remappr_radio_mic_len(report);

	if (mic < 0 || report == REMAPPR_RADIO_REPORT_NONE) {
		return REMAPPR_RP_EBADTYPE;
	}

	int fixed = fixed_payload_len(report);

	if (fixed >= 0 && payload_len != (size_t)fixed) {
		return REMAPPR_RP_EINVAL;
	}
	if (fixed < 0 && payload_len > (size_t)variable_payload_cap(report)) {
		return REMAPPR_RP_ETOOLONG;
	}

	size_t total = REMAPPR_RADIO_HDR_LEN + payload_len + (size_t)mic;

	if (out_cap < total) {
		return REMAPPR_RP_ENOSPC;
	}

	out[0] = report;
	out[1] = seq;
	if (payload_len > 0) {
		memcpy(&out[REMAPPR_RADIO_HDR_LEN], payload, payload_len);
	}
	memset(&out[REMAPPR_RADIO_HDR_LEN + payload_len], 0, (size_t)mic);

	if (view != NULL) {
		view->report = report;
		view->seq = seq;
		view->payload_off = REMAPPR_RADIO_HDR_LEN;
		view->payload_len = (uint16_t)payload_len;
		view->mic_off = (uint16_t)(REMAPPR_RADIO_HDR_LEN + payload_len);
	}
	return (int)total;
}

int remappr_radio_mouse_encode(const struct remappr_radio_mouse *m,
			       uint8_t out[REMAPPR_RADIO_MOUSE_PAYLOAD])
{
	if (m == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	out[0] = m->buttons;
	out[1] = (uint8_t)((uint16_t)m->dx & 0xFFU);
	out[2] = (uint8_t)(((uint16_t)m->dx >> 8) & 0xFFU);
	out[3] = (uint8_t)((uint16_t)m->dy & 0xFFU);
	out[4] = (uint8_t)(((uint16_t)m->dy >> 8) & 0xFFU);
	out[5] = (uint8_t)m->wheel;
	out[6] = (uint8_t)m->hwheel;
	return REMAPPR_RP_OK;
}

int remappr_radio_mouse_decode(const uint8_t in[REMAPPR_RADIO_MOUSE_PAYLOAD],
			       struct remappr_radio_mouse *m)
{
	if (in == NULL || m == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	m->buttons = in[0];
	m->dx = (int16_t)((uint16_t)in[1] | ((uint16_t)in[2] << 8));
	m->dy = (int16_t)((uint16_t)in[3] | ((uint16_t)in[4] << 8));
	m->wheel = (int8_t)in[5];
	m->hwheel = (int8_t)in[6];
	return REMAPPR_RP_OK;
}
