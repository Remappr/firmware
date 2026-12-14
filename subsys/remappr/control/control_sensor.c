/*
 * Remappr control core — the PART namespace (0x0A, was SENSOR;
 * docs/protocols/part-wire-v1.md): the parts present, each setting's descriptor and
 * value per channel, a live setting change, procedures with their status and
 * suggestions, live readings and what each part emits or accepts, each through
 * the ops subsys/remappr/part wires. Reply bodies come from lib/parts/settings;
 * the namespace is frozen at ns_version 1.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — SENSOR opcodes index a const table of {handler, mutating} records, as control_joystick.c does

#include <errno.h>

#include <zephyr/sys/util.h>

#include <remappr/byte_order.h>
#include <remappr/control.h>
#include <remappr/part.h>

/* An optional trailing byte of an argument (a channel), or 0 when absent. */
#define ARG_OPT(arg, arg_len, at) (((arg_len) > (at)) ? (arg)[at] : 0U)

#include "control_sensor.h"

typedef uint8_t (*sensor_verb_fn)(struct remappr_control *c, const uint8_t *arg,
				  uint16_t arg_len, uint8_t *data, size_t dcap,
				  uint16_t *dlen);

struct sensor_verb {
	sensor_verb_fn fn;
	bool mutating;
};

void remappr_control_set_sensor_ops(struct remappr_control *c,
				    const struct remappr_control_sensor_ops *ops,
				    void *user)
{
	c->sensor_ops = ops;
	c->sensor_user = user;
}

/* An op's result as a status: an unknown target is the caller's mistake, the
 * rest is the sensor's state. */
static uint8_t op_status(int err)
{
	if (err == 0) {
		return REMAPPR_CTRL_OK;
	}
	return (err == -EINVAL || err == -ENOENT) ? REMAPPR_CTRL_ERR_ARG
						  : REMAPPR_CTRL_ERR_STATE;
}

/* The descriptor of the sensor named by arg[0], or NULL. */
static const struct remappr_part_desc *sensor_desc(struct remappr_control *c,
						     const uint8_t *arg)
{
	const struct remappr_control_sensor_ops *ops = c->sensor_ops;

	return (arg[0] < ops->count(c->sensor_user)) ? ops->desc(c->sensor_user, arg[0])
						     : NULL;
}

/* An encoder's result as a status: a reply that does not fit the buffer. */
static uint8_t encoded(int err)
{
	return (err == 0) ? REMAPPR_CTRL_OK : REMAPPR_CTRL_ERR_ARG;
}

static uint8_t h_sensors(struct remappr_control *c, const uint8_t *arg,
			 uint16_t arg_len, uint8_t *data, size_t dcap, uint16_t *dlen)
{
	const struct remappr_part_desc *list[REMAPPR_CONTROL_SENSORS_MAX];
	const uint8_t total = MIN(c->sensor_ops->count(c->sensor_user),
				  (uint8_t)REMAPPR_CONTROL_SENSORS_MAX);
	const uint8_t first = (arg_len >= 1U) ? arg[0] : 0U;

	for (uint8_t i = 0; i < total; i++) {
		list[i] = c->sensor_ops->desc(c->sensor_user, i);
	}
	return encoded(remappr_part_enc_sensors(list, total, first, data, dcap, dlen));
}

static uint8_t h_setting(struct remappr_control *c, const uint8_t *arg,
			 uint16_t arg_len, uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (arg_len < REMAPPR_CONTROL_SENSOR_GET_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	if (c->sensor_ops->get == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	const struct remappr_part_desc *d = sensor_desc(c, arg);

	if (d == NULL || arg[1] >= d->setting_count) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	const struct remappr_part_setting *s = &d->settings[arg[1]];
	const uint8_t ch = ARG_OPT(arg, arg_len, 2U);
	int32_t value = 0;
	int32_t dflt = 0;
	const uint8_t st = op_status(c->sensor_ops->get(c->sensor_user, arg[0], ch, s->id,
							&value, &dflt));

	if (st != REMAPPR_CTRL_OK) {
		return st;
	}
	return encoded(remappr_part_enc_setting(s, remappr_part_per_channel(s) ? ch : 0U,
						value, dflt, data, dcap, dlen));
}

static uint8_t h_set(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		     uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (c->sensor_ops->set == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SENSOR_SET_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	int32_t applied = 0;
	const uint8_t st = op_status(c->sensor_ops->set(c->sensor_user, arg[0], arg[2], arg[1],
							(int32_t)rd_u32(&arg[3]), &applied));

	if (st != REMAPPR_CTRL_OK) {
		return st;
	}
	return encoded(remappr_part_enc_applied(applied, data, dcap, dlen));
}

static uint8_t h_procedure(struct remappr_control *c, const uint8_t *arg,
			   uint16_t arg_len, uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (arg_len < REMAPPR_CONTROL_SENSOR_GET_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	const struct remappr_part_desc *d = sensor_desc(c, arg);

	if (d == NULL || arg[1] >= d->procedure_count) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return encoded(remappr_part_enc_procedure(&d->procedures[arg[1]], data, dcap,
						       dlen));
}

static uint8_t h_run(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		     uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (c->sensor_ops->run == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SENSOR_RUN_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	struct remappr_part_status st = {0};
	const uint8_t rc = op_status(c->sensor_ops->run(c->sensor_user, arg[0], arg[3], arg[1],
							arg[2], &st));

	if (rc != REMAPPR_CTRL_OK) {
		return rc;
	}
	return encoded(remappr_part_enc_status(&st, data, dcap, dlen));
}

static uint8_t h_status(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
			uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (c->sensor_ops->status == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SENSOR_GET_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	struct remappr_part_status st = {0};
	const uint8_t rc = op_status(c->sensor_ops->status(c->sensor_user, arg[0],
							   ARG_OPT(arg, arg_len, 2U), arg[1],
							   &st));

	if (rc != REMAPPR_CTRL_OK) {
		return rc;
	}
	return encoded(remappr_part_enc_status(&st, data, dcap, dlen));
}

static uint8_t h_metrics(struct remappr_control *c, const uint8_t *arg,
			 uint16_t arg_len, uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (c->sensor_ops->metrics == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SENSOR_METRIC_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	const struct remappr_part_desc *d = sensor_desc(c, arg);
	int32_t values[REMAPPR_CONTROL_SENSOR_METRICS_MAX] = {0};

	if (d == NULL) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (d->metric_count > REMAPPR_CONTROL_SENSOR_METRICS_MAX) {
		return REMAPPR_CTRL_ERR_STATE;
	}

	const uint8_t rc = op_status(c->sensor_ops->metrics(c->sensor_user, arg[0],
							    ARG_OPT(arg, arg_len, 1U), values));

	if (rc != REMAPPR_CTRL_OK) {
		return rc;
	}
	return encoded(remappr_part_enc_metrics(d, values, data, dcap, dlen));
}

static uint8_t h_io(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		    uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (arg_len < REMAPPR_CONTROL_SENSOR_IO_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	const struct remappr_part_desc *d = sensor_desc(c, arg);

	if (d == NULL) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return encoded(remappr_part_enc_io(d, ARG_OPT(arg, arg_len, 1U), data, dcap, dlen));
}

static uint8_t h_result(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
			uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (c->sensor_ops->suggest == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SENSOR_RESULT_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	struct remappr_part_suggestion sg[REMAPPR_PART_SUGGEST_MAX];
	const int n = c->sensor_ops->suggest(c->sensor_user, arg[0], arg[2], arg[1], sg,
					     (uint8_t)ARRAY_SIZE(sg));

	if (n < 0) {
		return op_status(n);
	}
	return encoded(remappr_part_enc_suggestions(sg, (uint8_t)n, data, dcap, dlen));
}

static const struct sensor_verb verbs[] = {
	[REMAPPR_SENSOR_GET_SENSORS] = {h_sensors, false},
	[REMAPPR_SENSOR_GET_SETTING] = {h_setting, false},
	[REMAPPR_SENSOR_SET_SETTING] = {h_set, true},
	[REMAPPR_SENSOR_GET_PROCEDURE] = {h_procedure, false},
	[REMAPPR_SENSOR_RUN_PROCEDURE] = {h_run, true},
	[REMAPPR_SENSOR_GET_PROCEDURE_STATUS] = {h_status, false},
	[REMAPPR_SENSOR_GET_METRICS] = {h_metrics, false},
	[REMAPPR_SENSOR_GET_IO] = {h_io, false},
	[REMAPPR_SENSOR_GET_PROCEDURE_RESULT] = {h_result, false},
};

/* The status of verb @p cmd: ERR_CMD for an unknown one or with no ops wired,
 * ERR_AUTH for a mutating one outside a sealed envelope while auth is wired. */
static uint8_t run_verb(struct remappr_control *c, uint8_t cmd, const uint8_t *arg,
			uint16_t arg_len, uint8_t *data, size_t dcap, uint16_t *dlen,
			bool sealed)
{
	const struct sensor_verb *v = (cmd < ARRAY_SIZE(verbs)) ? &verbs[cmd] : NULL;

	if (v == NULL || v->fn == NULL || c->sensor_ops == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (!sealed && c->auth != NULL && v->mutating) {
		return REMAPPR_CTRL_ERR_AUTH;
	}
#else
	ARG_UNUSED(sealed);
#endif
	return v->fn(c, arg, arg_len, data, dcap, dlen);
}

size_t remappr_control_sensor_dispatch(struct remappr_control *c, const uint8_t *req,
				       size_t req_len, uint8_t *resp, size_t resp_cap,
				       bool sealed)
{
	if (req_len < REMAPPR_CONTROL_REQ_HDR_LEN || resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}

	const uint8_t cmd = req[0];
	uint16_t arg_len = rd_u16(&req[2]);
	uint16_t dlen = 0;

	/* Same framing as control.c: the declared arg length is clamped to what
	 * arrived. */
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
