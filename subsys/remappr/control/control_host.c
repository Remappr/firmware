// Pattern check: Strategy (Tier 1) — extended — dispatches through the remappr_control_host_ops table the host values service fills, as control_sensor.c does for the PART ops; verbs are a Dispatch Map.
/*
 * Remappr control core — the HOST namespace (display part design §4): the
 * keys the stored screens show, and the values the host pushes for them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/sys/util.h>

#include <remappr/byte_order.h>
#include <remappr/control.h>
#include <remappr/host_values.h>

#include "control_host.h"

void remappr_control_set_host_ops(struct remappr_control *c,
				  const struct remappr_control_host_ops *ops, void *user)
{
	c->host_ops = ops;
	c->host_user = user;
}

static uint8_t h_keys(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		      uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(arg);
	ARG_UNUSED(arg_len);
	if (dcap < 2U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	const int n = c->host_ops->keys(c->host_user, &data[2], (uint8_t)MIN(dcap - 2U, 255U));

	data[0] = 1U; /* ver */
	data[1] = (uint8_t)n;
	*dlen = (uint16_t)(2 + n);
	return REMAPPR_CTRL_OK;
}

static uint8_t h_set(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		     uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	if (arg_len < REMAPPR_HOST_SET_HDR_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	const int rc = c->host_ops->set(c->host_user, arg[0], arg[1], arg[2], arg[3],
					&arg[REMAPPR_HOST_SET_HDR_LEN],
					arg_len - REMAPPR_HOST_SET_HDR_LEN);

	if (rc == -ENOSPC) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	return (rc < 0) ? REMAPPR_CTRL_ERR_ARG : REMAPPR_CTRL_OK;
}

static uint8_t h_clear(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		       uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(arg);
	ARG_UNUSED(arg_len);
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	c->host_ops->clear(c->host_user);
	return REMAPPR_CTRL_OK;
}

static const struct {
	uint8_t (*fn)(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		      uint8_t *data, size_t dcap, uint16_t *dlen);
	bool mutating;
} verbs[] = {
	[REMAPPR_HOST_GET_KEYS] = {h_keys, false},
	[REMAPPR_HOST_SET_VALUE] = {h_set, true},
	[REMAPPR_HOST_CLEAR] = {h_clear, true},
};

static uint8_t run_verb(struct remappr_control *c, uint8_t cmd, const uint8_t *arg,
			uint16_t arg_len, uint8_t *data, size_t dcap, uint16_t *dlen, bool sealed)
{
	if (cmd >= ARRAY_SIZE(verbs) || verbs[cmd].fn == NULL || c->host_ops == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (!sealed && c->auth != NULL && verbs[cmd].mutating) {
		return REMAPPR_CTRL_ERR_AUTH;
	}
#else
	ARG_UNUSED(sealed);
#endif
	return verbs[cmd].fn(c, arg, arg_len, data, dcap, dlen);
}

size_t remappr_control_host_dispatch(struct remappr_control *c, const uint8_t *req,
				     size_t req_len, uint8_t *resp, size_t resp_cap, bool sealed)
{
	if (req_len < REMAPPR_CONTROL_REQ_HDR_LEN || resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}
	const uint8_t cmd = req[0];
	uint16_t arg_len = rd_u16(&req[2]);
	uint16_t dlen = 0;

	if (arg_len > req_len - REMAPPR_CONTROL_REQ_HDR_LEN) {
		arg_len = (uint16_t)(req_len - REMAPPR_CONTROL_REQ_HDR_LEN);
	}
	const uint8_t status = run_verb(c, cmd, &req[REMAPPR_CONTROL_REQ_HDR_LEN], arg_len,
					&resp[REMAPPR_CONTROL_RESP_HDR_LEN],
					resp_cap - REMAPPR_CONTROL_RESP_HDR_LEN, &dlen, sealed);

	resp[0] = cmd;
	resp[1] = req[1];
	resp[2] = status;
	resp[3] = 0;
	wr_u16(&resp[4], (status == REMAPPR_CTRL_OK) ? dlen : 0U);
	return REMAPPR_CONTROL_RESP_HDR_LEN + (size_t)((status == REMAPPR_CTRL_OK) ? dlen : 0U);
}
