/*
 * Sensor subsystem suite (sensor-settings plan §4, §4b, §6): a fake adapter
 * registered with REMAPPR_PART_DEFINE, driven through the real SENSOR verbs
 * of a control core and the subsystem's own calls. Covers settling (not ready,
 * then the hardware's values with the board defaults over them), a live value
 * until the next COMMIT, TBL_SENSOR validation and apply (a setting left out
 * goes back to its default), a gated option across a calibration and its
 * reset (and the status flag that says a result is stored), the personality's
 * own settings, metrics and lookup.
 *
 * The cases run in name order (test_1_ .. test_9_) over one settled sensor.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases plus a fake sensor adapter, no abstraction

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/config_store.h>
#include <remappr/control.h>
#include <remappr/part_registry.h>

#include "blob_builder.h"

/* ---- the fake adapter ------------------------------------------------------- */

static struct {
	bool ready;
	bool result;
	int32_t v[0x30];
	int sets;
	uint8_t state;
} fd;

static bool f_ready(const struct device *dev)
{
	ARG_UNUSED(dev);
	return fd.ready;
}

static int f_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	*value = fd.v[id];
	return 0;
}

static int f_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
		 int32_t *applied)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	fd.v[id] = value;
	fd.sets++;
	*applied = value;
	return 0;
}

static int f_status(const struct device *dev, uint8_t ch, uint8_t proc,
		    struct remappr_part_status *st)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	ARG_UNUSED(proc);
	*st = (struct remappr_part_status){
		.state = fd.state,
		.phase = (fd.state == REMAPPR_PART_STATE_RUNNING) ? 1U : 0U,
	};
	return 0;
}

/* One phase: BEGIN runs it, NEXT finishes it with a result, RESET forgets it. */
static int f_run(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t step,
		 struct remappr_part_status *st)
{
	if (step == REMAPPR_PART_STEP_BEGIN) {
		fd.state = REMAPPR_PART_STATE_RUNNING;
	} else if (step == REMAPPR_PART_STEP_NEXT && fd.state == REMAPPR_PART_STATE_RUNNING) {
		fd.state = REMAPPR_PART_STATE_DONE;
		fd.result = true;
	} else if (step == REMAPPR_PART_STEP_RESET) {
		fd.state = REMAPPR_PART_STATE_IDLE;
		fd.result = false;
	} else {
		return -EINVAL;
	}
	return f_status(dev, ch, proc, st);
}

static int f_metrics(const struct device *dev, uint8_t ch, int32_t *values)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	values[0] = 99;
	return 0;
}

static bool f_has_result(const struct device *dev, uint8_t ch, uint8_t proc)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	ARG_UNUSED(proc);
	return fd.result;
}

static const struct remappr_part_api fake_api = {
	.ready = f_ready,
	.get = f_get,
	.set = f_set,
	.run = f_run,
	.status = f_status,
	.metrics = f_metrics,
	.has_result = f_has_result,
};

static const struct remappr_part_setting fake_settings[] = {
	{.id = REMAPPR_SENSOR_LIFT_CUTOFF, .type = REMAPPR_PART_TYPE_ENUM,
	 .flags = REMAPPR_PART_FLAG_NEEDS_PROCEDURE, .option_count = 3,
	 .options = {REMAPPR_SENSOR_LIFT_1MM, REMAPPR_SENSOR_LIFT_2MM,
		     REMAPPR_SENSOR_LIFT_CALIBRATED},
	 .gated_mask = 1U << 2, .procedure = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION,
	 .name = "Lift"},
	{.id = REMAPPR_SENSOR_ANGLE_SNAP, .type = REMAPPR_PART_TYPE_BOOL, .name = "Snap"},
	{.id = REMAPPR_SENSOR_ANGLE_TUNE, .type = REMAPPR_PART_TYPE_INT, .min = -30,
	 .max = 30, .step = 1, .name = "Tune"},
	{.id = REMAPPR_SENSOR_RESOLUTION, .type = REMAPPR_PART_TYPE_INT,
	 .flags = REMAPPR_PART_FLAG_PERSONALITY, .min = 50, .max = 26000, .step = 50,
	 .name = "Resolution"},
};
static const struct remappr_part_procedure fake_procs[] = {
	{.id = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION, .phases = 1,
	 .flags = REMAPPR_PART_PROC_HAS_RESULT, .name = "Lift cal"},
};
static const struct remappr_part_metric fake_metrics[] = {
	{.id = REMAPPR_SENSOR_METRIC_SURFACE_QUALITY, .max = 182},
};
static const struct remappr_part_desc fake_desc = {
	.name = "FAKE", .cls = REMAPPR_SENSOR_CLASS_POINTER, .model_id = 0x3395,
	.settings = fake_settings, .setting_count = ARRAY_SIZE(fake_settings),
	.procedures = fake_procs, .procedure_count = 1,
	.metrics = fake_metrics, .metric_count = 1,
};

/* The board's remappr,setting-defaults: snap on, plus an id the adapter does
 * not list (logged and skipped). */
static const int32_t board_defaults[] = {REMAPPR_SENSOR_ANGLE_SNAP, 1, 0x7E, 5};

static const struct device fake_dev = {.name = "fake"};

REMAPPR_PART_DEFINE(fake_sensor_0, .desc = &fake_desc, .dev = &fake_dev,
		      .api = &fake_api, .defaults = board_defaults,
		      .default_count = ARRAY_SIZE(board_defaults));

/* ---- a control core to drive the verbs -------------------------------------- */

#define SLOT_SZ 1024
static uint8_t ram[REMAPPR_CONFIG_SLOTS][SLOT_SZ];
static uint8_t scratch[SLOT_SZ];
static struct remappr_config_store store;
static struct remappr_control ctrl;

static int r_read(void *c, uint8_t s, uint32_t o, void *d, size_t n)
{ ARG_UNUSED(c); memcpy(d, &ram[s][o], n); return 0; }
static int r_erase(void *c, uint8_t s)
{ ARG_UNUSED(c); memset(ram[s], 0xFF, SLOT_SZ); return 0; }
static int r_write(void *c, uint8_t s, uint32_t o, const void *d, size_t n)
{ ARG_UNUSED(c); memcpy(&ram[s][o], d, n); return 0; }

static const struct remappr_flash_backend be = {
	.slot_size = SLOT_SZ, .read = r_read, .erase = r_erase, .write = r_write,
};

#define URESP_INNER (1U + 8U)
#define URESP_DATA  (URESP_INNER + REMAPPR_CONTROL_RESP_HDR_LEN)
#define uni_status(resp) ((resp)[URESP_INNER + 2])
#define uni_data(resp)   (&(resp)[URESP_DATA])

static size_t req(uint8_t cmd, const uint8_t *arg, uint16_t arg_len, uint8_t *resp,
		  size_t cap)
{
	uint8_t buf[64] = {REMAPPR_CONTROL_UNIVERSAL_TAG, REMAPPR_UCH_VERSION,
			   REMAPPR_NS_SENSOR, 0, 0x10, 0, 0, 0, 0, cmd, 0x42,
			   (uint8_t)arg_len, 0};

	if (arg_len > 0U) { /* memcpy from NULL is undefined even for 0 bytes (UBSan) */
		memcpy(&buf[13], arg, arg_len);
	}
	return remappr_control_dispatch_universal(&ctrl, buf, 13U + arg_len, resp, cap);
}

static int32_t rd32(const uint8_t *p)
{
	return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
			 ((uint32_t)p[3] << 24));
}

/* GET_SETTING at @p pos: status, and value / default from the reply. */
static uint8_t get_setting(uint8_t pos, int32_t *value, int32_t *dflt)
{
	const uint8_t arg[] = {0, pos};
	uint8_t resp[64];

	req(REMAPPR_SENSOR_GET_SETTING, arg, sizeof(arg), resp, sizeof(resp));
	*value = rd32(&uni_data(resp)[6]);
	*dflt = rd32(&uni_data(resp)[10]);
	return uni_status(resp);
}

static uint8_t set_setting(uint8_t id, int32_t value)
{
	const uint8_t arg[] = {0, id, 0, (uint8_t)value, (uint8_t)(value >> 8),
			       (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
	uint8_t resp[64];

	req(REMAPPR_SENSOR_SET_SETTING, arg, sizeof(arg), resp, sizeof(resp));
	return uni_status(resp);
}

/* The flags byte of the last procedure status reply. */
static uint8_t last_flags;

static uint8_t run(uint8_t step)
{
	const uint8_t arg[] = {0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION, step, 0};
	uint8_t resp[64];

	req(REMAPPR_SENSOR_RUN_PROCEDURE, arg, sizeof(arg), resp, sizeof(resp));
	last_flags = uni_data(resp)[8];
	return uni_status(resp);
}

/* GET_PROCEDURE_STATUS: its state; the flags go to last_flags. */
static uint8_t proc_state(void)
{
	const uint8_t arg[] = {0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION};
	uint8_t resp[64];
	size_t n = req(REMAPPR_SENSOR_GET_PROCEDURE_STATUS, arg, sizeof(arg), resp,
		       sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + 9U, "status carries its flags");
	last_flags = uni_data(resp)[8];
	return uni_data(resp)[1];
}

/* A blob whose TBL_SENSOR holds @p e. */
static void sensor_blob(struct bb *b, const struct remappr_part_entry *e, uint8_t n)
{
	bb_init(b);
	bb_table_begin(b, REMAPPR_TBL_SENSOR, 1);
	bb_put16(b, n);
	for (uint8_t i = 0; i < n; i++) {
		bb_put8(b, e[i].sensor);
		bb_put8(b, e[i].id);
		bb_put8(b, e[i].ch);
		bb_put8(b, 0);
		bb_put32(b, (uint32_t)e[i].value);
	}
	bb_table_end(b);
	bb_finalize(b, 2, 1, 1);
}

static void *suite_setup(void)
{
	const struct remappr_device_info info = {.schema_version = 2, .hw_rev = 1};

	memset(&fd, 0, sizeof(fd));
	fd.v[REMAPPR_SENSOR_LIFT_CUTOFF] = REMAPPR_SENSOR_LIFT_1MM;
	fd.v[REMAPPR_SENSOR_RESOLUTION] = 800;
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	remappr_control_init(&ctrl, &info, &store, NULL, NULL);
	remappr_part_control_wire(&ctrl);
	zassert_ok(remappr_part_start());
	return NULL;
}

ZTEST_SUITE(part_svc, NULL, suite_setup, NULL, NULL, NULL);

/* ---- cases --------------------------------------------------------------------- */

ZTEST(part_svc, test_1_not_ready_answers_state)
{
	int32_t v;
	int32_t d;

	zassert_equal(get_setting(1, &v, &d), REMAPPR_CTRL_ERR_STATE);
	zassert_equal(set_setting(REMAPPR_SENSOR_ANGLE_TUNE, 3), REMAPPR_CTRL_ERR_STATE);
}

ZTEST(part_svc, test_2_settles_with_the_board_defaults)
{
	int32_t v;
	int32_t d;

	fd.ready = true;
	zassert_equal(get_setting(1, &v, &d), REMAPPR_CTRL_OK);
	zassert_equal(v, 1, "board default applied");
	zassert_equal(d, 1, "and is the default");
	zassert_equal(get_setting(0, &v, &d), REMAPPR_CTRL_OK);
	zassert_equal(d, REMAPPR_SENSOR_LIFT_1MM, "the hardware's value");
	zassert_equal(get_setting(2, &v, &d), REMAPPR_CTRL_OK);
	zassert_equal(v, 0);
	zassert_equal(d, 0);
}

ZTEST(part_svc, test_3_live_value_until_commit)
{
	zassert_equal(set_setting(REMAPPR_SENSOR_ANGLE_TUNE, 7), REMAPPR_CTRL_OK);
	zassert_equal(fd.v[REMAPPR_SENSOR_ANGLE_TUNE], 7);
	zassert_equal(set_setting(REMAPPR_SENSOR_ANGLE_TUNE, 31), REMAPPR_CTRL_ERR_ARG);
	/* A commit with no TBL_SENSOR: every setting back to its default. */
	zassert_equal(remappr_part_config_apply(NULL, 0), REMAPPR_CONFIG_OK);
	zassert_equal(fd.v[REMAPPR_SENSOR_ANGLE_TUNE], 0);
	zassert_equal(fd.v[REMAPPR_SENSOR_ANGLE_SNAP], 1, "board default stays");
}

ZTEST(part_svc, test_4_config_check)
{
	const struct remappr_part_entry ok[] = {{0, REMAPPR_SENSOR_ANGLE_TUNE, 0, -4}};
	const struct remappr_part_entry no_sensor[] = {{1, REMAPPR_SENSOR_ANGLE_TUNE, 0, -4}};
	const struct remappr_part_entry personality[] = {{0, REMAPPR_SENSOR_RESOLUTION, 0, 800}};
	struct bb b;

	sensor_blob(&b, ok, 1);
	zassert_equal(remappr_part_config_check(b.buf, b.len), REMAPPR_CONFIG_OK);
	sensor_blob(&b, no_sensor, 1);
	zassert_equal(remappr_part_config_check(b.buf, b.len), REMAPPR_CONFIG_ERR_REFERENCE);
	sensor_blob(&b, personality, 1);
	zassert_equal(remappr_part_config_check(b.buf, b.len), REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(part_svc, test_5_config_apply_and_left_out_back_to_default)
{
	const struct remappr_part_entry both[] = {
		{0, REMAPPR_SENSOR_ANGLE_TUNE, 0, -4},
		{0, REMAPPR_SENSOR_LIFT_CUTOFF, 0, REMAPPR_SENSOR_LIFT_2MM},
	};
	struct bb b;

	sensor_blob(&b, both, 2);
	zassert_equal(remappr_part_config_apply(b.buf, b.len), REMAPPR_CONFIG_OK);
	zassert_equal(fd.v[REMAPPR_SENSOR_ANGLE_TUNE], -4);
	zassert_equal(fd.v[REMAPPR_SENSOR_LIFT_CUTOFF], REMAPPR_SENSOR_LIFT_2MM);

	sensor_blob(&b, &both[1], 1);
	zassert_equal(remappr_part_config_apply(b.buf, b.len), REMAPPR_CONFIG_OK);
	zassert_equal(fd.v[REMAPPR_SENSOR_ANGLE_TUNE], 0, "left out: default");
	zassert_equal(fd.v[REMAPPR_SENSOR_LIFT_CUTOFF], REMAPPR_SENSOR_LIFT_2MM);
}

ZTEST(part_svc, test_6_gated_option_follows_the_procedure)
{
	const struct remappr_part_entry cal[] = {
		{0, REMAPPR_SENSOR_LIFT_CUTOFF, 0, REMAPPR_SENSOR_LIFT_CALIBRATED},
	};
	struct bb b;

	zassert_equal(proc_state(), REMAPPR_PART_STATE_IDLE);
	zassert_equal(last_flags, 0, "nothing stored");
	zassert_equal(set_setting(REMAPPR_SENSOR_LIFT_CUTOFF, REMAPPR_SENSOR_LIFT_CALIBRATED),
		      REMAPPR_CTRL_ERR_STATE, "no calibration yet");
	sensor_blob(&b, cal, 1);
	zassert_equal(remappr_part_config_check(b.buf, b.len), REMAPPR_CONFIG_OK,
		      "a config stays portable between units");
	zassert_equal(remappr_part_config_apply(b.buf, b.len), REMAPPR_CONFIG_OK);
	zassert_equal(fd.v[REMAPPR_SENSOR_LIFT_CUTOFF], REMAPPR_SENSOR_LIFT_1MM,
		      "falls back to the default");

	zassert_equal(run(REMAPPR_PART_STEP_BEGIN), REMAPPR_CTRL_OK);
	zassert_equal(last_flags, 0, "running, nothing stored yet");
	zassert_equal(run(REMAPPR_PART_STEP_NEXT), REMAPPR_CTRL_OK);
	zassert_equal(last_flags, REMAPPR_PART_STATUS_HAS_RESULT, "the run left a result");
	zassert_equal(set_setting(REMAPPR_SENSOR_LIFT_CUTOFF, REMAPPR_SENSOR_LIFT_CALIBRATED),
		      REMAPPR_CTRL_OK, "calibrated now");
	zassert_equal(fd.v[REMAPPR_SENSOR_LIFT_CUTOFF], REMAPPR_SENSOR_LIFT_CALIBRATED);

	zassert_equal(run(REMAPPR_PART_STEP_RESET), REMAPPR_CTRL_OK);
	zassert_equal(last_flags, 0, "forgotten");
	zassert_equal(fd.v[REMAPPR_SENSOR_LIFT_CUTOFF], REMAPPR_SENSOR_LIFT_1MM,
		      "a forgotten result drops the gated option");
	zassert_equal(run(REMAPPR_PART_STEP_NEXT), REMAPPR_CTRL_ERR_ARG, "step out of order");

	/* A result restored at boot: idle, and the status says one is stored. */
	fd.result = true;
	zassert_equal(proc_state(), REMAPPR_PART_STATE_IDLE);
	zassert_equal(last_flags, REMAPPR_PART_STATUS_HAS_RESULT, "restored result");
	fd.result = false;
}

ZTEST(part_svc, test_7_personality_setting)
{
	int32_t applied = 0;
	int32_t v;
	int32_t d;

	zassert_ok(remappr_part_set(0, REMAPPR_SENSOR_RESOLUTION, 1234, &applied));
	zassert_equal(applied, 1250, "snapped to the 50 step");
	zassert_equal(fd.v[REMAPPR_SENSOR_RESOLUTION], 1250);
	zassert_equal(set_setting(REMAPPR_SENSOR_RESOLUTION, 1600), REMAPPR_CTRL_ERR_STATE,
		      "the personality owns it");
	zassert_equal(get_setting(3, &v, &d), REMAPPR_CTRL_OK);
	zassert_equal(v, 1250);
	zassert_equal(d, 1250, "no default of its own");
	zassert_equal(remappr_part_set(0, 0x7E, 1, &applied), -ENOENT);
	zassert_equal(remappr_part_set(1, REMAPPR_SENSOR_RESOLUTION, 800, &applied), -ENOENT);
}

ZTEST(part_svc, test_8_list_and_metrics)
{
	const uint8_t sensor0[] = {0};
	uint8_t resp[64];

	req(REMAPPR_SENSOR_GET_SENSORS, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(uni_data(resp)[1], 1, "one sensor");
	zassert_equal(uni_data(resp)[4], REMAPPR_SENSOR_CLASS_POINTER);

	req(REMAPPR_SENSOR_GET_METRICS, sensor0, 1, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd32(&uni_data(resp)[3]), 99);
}

ZTEST(part_svc, test_9_find)
{
	zassert_equal(remappr_part_count(), 1);
	zassert_equal(remappr_part_find(REMAPPR_SENSOR_CLASS_POINTER, REMAPPR_SENSOR_RESOLUTION),
		      0);
	zassert_equal(remappr_part_find(REMAPPR_SENSOR_CLASS_IMU, REMAPPR_SENSOR_RESOLUTION),
		      -ENOENT);
	zassert_equal(remappr_part_find(REMAPPR_SENSOR_CLASS_POINTER, REMAPPR_SENSOR_STAY_AWAKE),
		      -ENOENT);
}

ZTEST(part_svc, test_9_find_next)
{
	const int first = remappr_part_find(REMAPPR_SENSOR_CLASS_POINTER,
					    REMAPPR_SENSOR_RESOLUTION);

	zassert_equal(first, 0);
	zassert_equal(remappr_part_find_next((uint8_t)(first + 1), REMAPPR_SENSOR_CLASS_POINTER,
					     REMAPPR_SENSOR_RESOLUTION),
		      -ENOENT, "one part of the class");
}

ZTEST(part_svc, test_a_reset_to_the_settled_default)
{
	int32_t applied = 0;

	/* test_7 left RESOLUTION at 1250; at settle it held 800. */
	zassert_ok(remappr_part_set(0, REMAPPR_SENSOR_RESOLUTION, 2000, &applied));
	zassert_ok(remappr_part_reset(0, REMAPPR_SENSOR_RESOLUTION, &applied));
	zassert_equal(applied, 800, "the personality setting's value at settle");
	zassert_equal(fd.v[REMAPPR_SENSOR_RESOLUTION], 800);

	/* A plain setting goes back to its board default. */
	zassert_ok(remappr_part_set(0, REMAPPR_SENSOR_ANGLE_SNAP, 0, &applied));
	zassert_ok(remappr_part_reset(0, REMAPPR_SENSOR_ANGLE_SNAP, &applied));
	zassert_equal(applied, 1, "remappr,setting-defaults over the hardware");

	zassert_equal(remappr_part_reset(0, 0x7E, &applied), -ENOENT);
	zassert_equal(remappr_part_reset(1, REMAPPR_SENSOR_RESOLUTION, &applied), -ENOENT);
}

/* TBL_PART is host-written: remappr_part_config_check (the store's COMMIT gate)
 * on random entries against the real registry never crashes and answers only
 * OK, REFERENCE or BOUNDS — or TABLE_FRAME exactly when an entry names a
 * channel, which sensor_blob()'s version-1 table cannot carry. Read-only, so
 * it leaves the parts as the tests before it set them. */
ZTEST(part_svc, test_b_config_check_fuzz)
{
	static const uint8_t ids[] = {REMAPPR_SENSOR_RESOLUTION, REMAPPR_SENSOR_LIFT_CUTOFF,
				      REMAPPR_SENSOR_ANGLE_SNAP, REMAPPR_SENSOR_ANGLE_TUNE};
	static const int32_t edges[] = {INT32_MIN, -31, -1, 0, 1, 2, 30, 800, INT32_MAX};
	struct remappr_part_entry e[6];
	uint32_t rng = 0x9A27C4EU;
	struct bb b;

	for (int iter = 0; iter < 5000; iter++) {
		rng = rng * 1664525U + 1013904223U;
		const uint8_t n = (uint8_t)((rng >> 8) % (ARRAY_SIZE(e) + 1U));
		bool channel = false;

		for (uint8_t i = 0; i < n; i++) {
			rng = rng * 1664525U + 1013904223U;
			e[i] = (struct remappr_part_entry){
				.sensor = (uint8_t)((rng >> 4) % 3U),
				.id = ((rng >> 8) & 7U) ? ids[(rng >> 12) % ARRAY_SIZE(ids)]
							: (uint8_t)(rng >> 16),
				.ch = (uint8_t)(((rng >> 20) & 7U) ? 0U : (rng >> 24)),
				.value = edges[(rng >> 9) % ARRAY_SIZE(edges)],
			};
			channel = channel || (e[i].ch != 0U);
		}
		sensor_blob(&b, e, n);

		const int rc = remappr_part_config_check(b.buf, b.len);

		if (channel) {
			zassert_equal(rc, REMAPPR_CONFIG_ERR_TABLE_FRAME, "v1 channel: rc=%d", rc);
			continue;
		}
		zassert_true(rc == REMAPPR_CONFIG_OK || rc == REMAPPR_CONFIG_ERR_REFERENCE ||
				     rc == REMAPPR_CONFIG_ERR_BOUNDS,
			     "rc=%d", rc);
	}
}
