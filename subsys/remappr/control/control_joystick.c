/*
 * Remappr control core — the JOYSTICK namespace (0x03, input-layout plan §4):
 * live axis state, the live axis map and deadzones, calibration and the axis
 * config read-back, each through the ops the joystick app wires. Wire layouts
 * are in subsys/remappr/control/include/remappr/control.h; the namespace is provisional (manifest
 * ns_version 0).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — JOYSTICK opcodes index a const table of {handler, mutating} records

#include <errno.h>

#include <zephyr/sys/util.h>

#include <remappr/byte_order.h>
#include <remappr/control.h>

#include "control_joystick.h"

typedef uint8_t (*joy_verb_fn)(struct remappr_control *c, const uint8_t *arg,
			       uint16_t arg_len, uint8_t *data, size_t dcap,
			       uint16_t *dlen);

struct joy_verb {
	joy_verb_fn fn;
	bool mutating;
};

void remappr_control_set_joystick_ops(struct remappr_control *c,
				      const struct remappr_control_joystick_ops *ops,
				      void *user)
{
	c->joystick_ops = ops;
	c->joystick_user = user;
}

static uint8_t clamp_count(uint8_t n)
{
	return (n > REMAPPR_CONTROL_JOY_AXES_MAX) ? (uint8_t)REMAPPR_CONTROL_JOY_AXES_MAX
						  : n;
}

static uint8_t h_axis_state(struct remappr_control *c, const uint8_t *arg,
			    uint16_t arg_len, uint8_t *data, size_t dcap,
			    uint16_t *dlen)
{
	struct remappr_control_joy_state st = {0};

	(void)arg;
	(void)arg_len;
	if (c->joystick_ops->get_axis_state == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (c->joystick_ops->get_axis_state(c->joystick_user, &st) != 0) {
		return REMAPPR_CTRL_ERR_STATE;
	}

	uint8_t n = clamp_count(st.count);
	size_t need = REMAPPR_CONTROL_JOY_STATE_HDR_LEN +
		      n * REMAPPR_CONTROL_JOY_STATE_AXIS_LEN +
		      REMAPPR_CONTROL_JOY_STATE_TAIL_LEN;

	if (dcap < need) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	data[0] = 1U; /* reply format version */
	data[1] = n;
	uint8_t *p = &data[REMAPPR_CONTROL_JOY_STATE_HDR_LEN];

	for (uint8_t i = 0; i < n; i++, p += REMAPPR_CONTROL_JOY_STATE_AXIS_LEN) {
		wr_u16(&p[0], (uint16_t)st.axis[i].raw);
		wr_u16(&p[2], (uint16_t)st.axis[i].value);
	}
	wr_u32(&p[0], st.buttons);
	p[4] = st.hat;
	*dlen = (uint16_t)need;
	return REMAPPR_CTRL_OK;
}

static void put_axis_config(uint8_t *p, const struct remappr_control_joy_axis_config *a)
{
	p[0] = a->out_axis;
	p[1] = a->flags;
	p[2] = a->curve;
	p[3] = a->inner_pct;
	p[4] = a->outer_pct;
	wr_u16(&p[5], (uint16_t)a->min);
	wr_u16(&p[7], (uint16_t)a->centre);
	wr_u16(&p[9], (uint16_t)a->max);
}

static void put_axis_cal(uint8_t *p, const struct remappr_control_joy_axis_config *a)
{
	p[0] = (a->fuzz > UINT8_MAX) ? UINT8_MAX : (uint8_t)a->fuzz;
	p[1] = a->cal_flags;
}

static uint8_t h_axis_config(struct remappr_control *c, const uint8_t *arg,
			     uint16_t arg_len, uint8_t *data, size_t dcap,
			     uint16_t *dlen)
{
	struct remappr_control_joy_config cfg = {0};

	(void)arg;
	(void)arg_len;
	if (c->joystick_ops->get_axis_config == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (c->joystick_ops->get_axis_config(c->joystick_user, &cfg) != 0) {
		return REMAPPR_CTRL_ERR_STATE;
	}

	uint8_t n = clamp_count(cfg.count);
	size_t entries = REMAPPR_CONTROL_JOY_CONFIG_HDR_LEN +
			 n * REMAPPR_CONTROL_JOY_CONFIG_AXIS_LEN;
	size_t need = entries + n * REMAPPR_CONTROL_JOY_CONFIG_CAL_LEN;

	if (dcap < need) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	data[0] = 1U; /* reply format version */
	data[1] = cfg.hat_ways;
	data[2] = n;
	for (uint8_t i = 0; i < n; i++) {
		put_axis_config(&data[REMAPPR_CONTROL_JOY_CONFIG_HDR_LEN +
				      i * REMAPPR_CONTROL_JOY_CONFIG_AXIS_LEN],
				&cfg.axis[i]);
		/* Appended past the entries, so a v1 reader that stops there is
		 * unaffected. */
		put_axis_cal(&data[entries + i * REMAPPR_CONTROL_JOY_CONFIG_CAL_LEN],
			     &cfg.axis[i]);
	}
	*dlen = (uint16_t)need;
	return REMAPPR_CTRL_OK;
}

static uint8_t h_axis_map(struct remappr_control *c, const uint8_t *arg,
			  uint16_t arg_len, uint8_t *data, size_t dcap,
			  uint16_t *dlen)
{
	(void)data;
	(void)dcap;
	(void)dlen;
	if (c->joystick_ops->set_axis_map == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SET_AXIS_MAP_ARGLEN ||
	    c->joystick_ops->set_axis_map(c->joystick_user, arg[0], arg[1],
					  arg[2]) != 0) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return REMAPPR_CTRL_OK;
}

static uint8_t h_deadzone(struct remappr_control *c, const uint8_t *arg,
			  uint16_t arg_len, uint8_t *data, size_t dcap,
			  uint16_t *dlen)
{
	(void)data;
	(void)dcap;
	(void)dlen;
	if (c->joystick_ops->set_deadzone == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SET_DEADZONE_ARGLEN ||
	    c->joystick_ops->set_deadzone(c->joystick_user, arg[0], arg[1],
					  arg[2]) != 0) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return REMAPPR_CTRL_OK;
}

/* The FINISH reply: the deadzones the capture suggests, when the app reports
 * them. No data otherwise (a FINISH reply was empty before it carried these). */
static uint8_t put_suggest(struct remappr_control *c, uint8_t *data,
			   size_t dcap, uint16_t *dlen)
{
	struct remappr_control_joy_suggest s = {0};

	if (c->joystick_ops->cal_suggest == NULL ||
	    c->joystick_ops->cal_suggest(c->joystick_user, &s) != 0) {
		return REMAPPR_CTRL_OK;
	}

	uint8_t n = clamp_count(s.count);
	size_t need = REMAPPR_CONTROL_JOY_SUGGEST_HDR_LEN +
		      n * REMAPPR_CONTROL_JOY_SUGGEST_AXIS_LEN;

	if (dcap < need) {
		return REMAPPR_CTRL_OK;
	}
	data[0] = 1U; /* reply format version */
	data[1] = n;
	for (uint8_t i = 0; i < n; i++) {
		data[REMAPPR_CONTROL_JOY_SUGGEST_HDR_LEN + 2U * i] = s.inner_pct[i];
		data[REMAPPR_CONTROL_JOY_SUGGEST_HDR_LEN + 2U * i + 1U] = s.outer_pct[i];
	}
	*dlen = (uint16_t)need;
	return REMAPPR_CTRL_OK;
}

static uint8_t h_calibrate(struct remappr_control *c, const uint8_t *arg,
			   uint16_t arg_len, uint8_t *data, size_t dcap,
			   uint16_t *dlen)
{
	if (c->joystick_ops->calibrate == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_CALIBRATE_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	int rc = c->joystick_ops->calibrate(c->joystick_user, arg[0], arg[1]);

	if (rc != 0) {
		return (rc == -EINVAL) ? REMAPPR_CTRL_ERR_ARG : REMAPPR_CTRL_ERR_STATE;
	}
	if (arg[1] != REMAPPR_JOY_CAL_FINISH) {
		return REMAPPR_CTRL_OK;
	}
	return put_suggest(c, data, dcap, dlen);
}

static const struct joy_verb verbs[] = {
	[REMAPPR_JOYSTICK_GET_AXIS_STATE] = {h_axis_state, false},
	[REMAPPR_JOYSTICK_SET_AXIS_MAP] = {h_axis_map, true},
	[REMAPPR_JOYSTICK_SET_DEADZONE] = {h_deadzone, true},
	[REMAPPR_JOYSTICK_CALIBRATE] = {h_calibrate, true},
	[REMAPPR_JOYSTICK_GET_AXIS_CONFIG] = {h_axis_config, false},
};

/* The status of verb @p cmd: ERR_CMD for an unknown one or with no ops wired,
 * ERR_AUTH for a mutating one outside a sealed envelope while auth is wired. */
static uint8_t run_verb(struct remappr_control *c, uint8_t cmd, const uint8_t *arg,
			uint16_t arg_len, uint8_t *data, size_t dcap,
			uint16_t *dlen, bool sealed)
{
	const struct joy_verb *v = (cmd < ARRAY_SIZE(verbs)) ? &verbs[cmd] : NULL;

	if (v == NULL || v->fn == NULL || c->joystick_ops == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (!sealed && c->auth != NULL && v->mutating) {
		return REMAPPR_CTRL_ERR_AUTH;
	}
#else
	(void)sealed;
#endif
	return v->fn(c, arg, arg_len, data, dcap, dlen);
}

size_t remappr_control_joystick_dispatch(struct remappr_control *c,
					 const uint8_t *req, size_t req_len,
					 uint8_t *resp, size_t resp_cap, bool sealed)
{
	if (req_len < REMAPPR_CONTROL_REQ_HDR_LEN ||
	    resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}

	uint8_t cmd = req[0];
	uint16_t arg_len = rd_u16(&req[2]);
	uint16_t dlen = 0;

	/* Same framing as control.c: the declared arg length is clamped to what
	 * arrived. */
	if (arg_len > req_len - REMAPPR_CONTROL_REQ_HDR_LEN) {
		arg_len = (uint16_t)(req_len - REMAPPR_CONTROL_REQ_HDR_LEN);
	}

	uint8_t status = run_verb(c, cmd, &req[REMAPPR_CONTROL_REQ_HDR_LEN], arg_len,
				  &resp[REMAPPR_CONTROL_RESP_HDR_LEN],
				  resp_cap - REMAPPR_CONTROL_RESP_HDR_LEN, &dlen, sealed);

	resp[0] = cmd;
	resp[1] = req[1];
	resp[2] = status;
	resp[3] = 0;
	wr_u16(&resp[4], dlen);
	return REMAPPR_CONTROL_RESP_HDR_LEN + (size_t)dlen;
}
