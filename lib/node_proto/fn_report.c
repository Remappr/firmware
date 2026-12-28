/*
 * §9.2 function report payload codec (lib/node_proto/include/remappr/node_proto_msg.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <remappr/node_proto.h>

static bool report_valid(uint8_t fn, uint8_t instance, size_t len)
{
	return fn == REMAPPR_FN_REPORT_GAMEPAD && instance == 0U &&
	       len == REMAPPR_FN_REPORT_GAMEPAD_LEN;
}

int remappr_fn_report_encode(const struct remappr_fn_report *r, uint8_t *out, size_t out_cap)
{
	if (r == NULL || out == NULL || r->data == NULL ||
	    !report_valid(r->fn, r->instance, r->len)) {
		return REMAPPR_NP_EINVAL;
	}
	if (out_cap < REMAPPR_FN_REPORT_HDR_LEN + (size_t)r->len) {
		return REMAPPR_NP_ENOSPC;
	}
	out[0] = r->fn;
	out[1] = r->instance;
	out[2] = r->seq;
	memcpy(&out[REMAPPR_FN_REPORT_HDR_LEN], r->data, r->len);
	return (int)(REMAPPR_FN_REPORT_HDR_LEN + r->len);
}

int remappr_fn_report_decode(const uint8_t *in, size_t len, struct remappr_fn_report *r)
{
	if (in == NULL || r == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len <= REMAPPR_FN_REPORT_HDR_LEN) {
		return REMAPPR_NP_ETOOSHORT;
	}
	if (!report_valid(in[0], in[1], len - REMAPPR_FN_REPORT_HDR_LEN)) {
		return REMAPPR_NP_EINVAL;
	}
	r->fn = in[0];
	r->instance = in[1];
	r->seq = in[2];
	r->len = (uint8_t)(len - REMAPPR_FN_REPORT_HDR_LEN);
	r->data = &in[REMAPPR_FN_REPORT_HDR_LEN];
	return REMAPPR_NP_OK;
}

bool remappr_fn_report_gamepad_at_rest(const uint8_t data[REMAPPR_FN_REPORT_GAMEPAD_LEN])
{
	static const uint8_t rest[REMAPPR_FN_REPORT_GAMEPAD_LEN] = {[4] = 8U /* hat centred */};

	return memcmp(data, rest, sizeof(rest)) == 0;
}
