/*
 * Remappr control core — the SENSOR namespace (0x0A, sensor-settings plan §3):
 * the sensors present, each setting's descriptor and value, a live setting
 * change, procedures and their status, and live readings, each through the ops
 * subsys/remappr/sensor wires. Reply bodies come from lib/sensors/settings; the
 * namespace is provisional (manifest ns_version 0).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: Dispatch Map (Tier 0) — applied — SENSOR opcodes index a const table of {handler, mutating} records, as control_joystick.c does

#include <errno.h>

#include <zephyr/sys/util.h>

#include <remappr/byte_order.h>
#include <remappr/control.h>
#include <remappr/sensor.h>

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
static const struct remappr_sensor_desc *sensor_desc(struct remappr_control *c,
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
	const struct remappr_sensor_desc *list[REMAPPR_CONTROL_SENSORS_MAX];
	const uint8_t total = MIN(c->sensor_ops->count(c->sensor_user),
				  (uint8_t)REMAPPR_CONTROL_SENSORS_MAX);
	const uint8_t first = (arg_len >= 1U) ? arg[0] : 0U;

	for (uint8_t i = 0; i < total; i++) {
		list[i] = c->sensor_ops->desc(c->sensor_user, i);
	}
	return encoded(remappr_sensor_enc_sensors(list, total, first, data, dcap, dlen));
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

	const struct remappr_sensor_desc *d = sensor_desc(c, arg);

	if (d == NULL || arg[1] >= d->setting_count) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	const struct remappr_sensor_setting *s = &d->settings[arg[1]];
	int32_t value = 0;
	int32_t dflt = 0;
	const uint8_t st = op_status(c->sensor_ops->get(c->sensor_user, arg[0], s->id,
							&value, &dflt));

	if (st != REMAPPR_CTRL_OK) {
		return st;
	}
	return encoded(remappr_sensor_enc_setting(s, value, dflt, data, dcap, dlen));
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
	const uint8_t st = op_status(c->sensor_ops->set(c->sensor_user, arg[0], arg[1],
							(int32_t)rd_u32(&arg[2]), &applied));

	if (st != REMAPPR_CTRL_OK) {
		return st;
	}
	return encoded(remappr_sensor_enc_applied(applied, data, dcap, dlen));
}

static uint8_t h_procedure(struct remappr_control *c, const uint8_t *arg,
			   uint16_t arg_len, uint8_t *data, size_t dcap, uint16_t *dlen)
{
	if (arg_len < REMAPPR_CONTROL_SENSOR_GET_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	const struct remappr_sensor_desc *d = sensor_desc(c, arg);

	if (d == NULL || arg[1] >= d->procedure_count) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return encoded(remappr_sensor_enc_procedure(&d->procedures[arg[1]], data, dcap,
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

	struct remappr_sensor_status st = {0};
	const uint8_t rc = op_status(c->sensor_ops->run(c->sensor_user, arg[0], arg[1],
							arg[2], &st));

	if (rc != REMAPPR_CTRL_OK) {
		return rc;
	}
	return encoded(remappr_sensor_enc_status(&st, data, dcap, dlen));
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

	struct remappr_sensor_status st = {0};
	const uint8_t rc = op_status(c->sensor_ops->status(c->sensor_user, arg[0], arg[1],
							   &st));

	if (rc != REMAPPR_CTRL_OK) {
		return rc;
	}
	return encoded(remappr_sensor_enc_status(&st, data, dcap, dlen));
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

	const struct remappr_sensor_desc *d = sensor_desc(c, arg);
	int32_t values[REMAPPR_CONTROL_SENSOR_METRICS_MAX] = {0};

	if (d == NULL) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (d->metric_count > REMAPPR_CONTROL_SENSOR_METRICS_MAX) {
		return REMAPPR_CTRL_ERR_STATE;
	}

	const uint8_t rc = op_status(c->sensor_ops->metrics(c->sensor_user, arg[0], values));

	if (rc != REMAPPR_CTRL_OK) {
		return rc;
	}
	return encoded(remappr_sensor_enc_metrics(d, values, data, dcap, dlen));
}

static const struct sensor_verb verbs[] = {
	[REMAPPR_SENSOR_GET_SENSORS] = {h_sensors, false},
	[REMAPPR_SENSOR_GET_SETTING] = {h_setting, false},
	[REMAPPR_SENSOR_SET_SETTING] = {h_set, true},
	[REMAPPR_SENSOR_GET_PROCEDURE] = {h_procedure, false},
	[REMAPPR_SENSOR_RUN_PROCEDURE] = {h_run, true},
	[REMAPPR_SENSOR_GET_PROCEDURE_STATUS] = {h_status, false},
	[REMAPPR_SENSOR_GET_METRICS] = {h_metrics, false},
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
