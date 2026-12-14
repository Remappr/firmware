// Pattern check: Adapter (Tier 1) — extended — maps the part registry ids onto the matrix driver's own calls (<remappr/kbd_matrix.h>), as drivers/input/paw3395/remappr_paw3395_adapter.c does for the PAW3395.
/*
 * Remappr keyboard matrix — part adapter. What a scanned matrix can do, as the
 * generic part registry states it: its scan period and its press / release
 * debounce windows. Each id maps onto the driver calls that already exist; the
 * driver itself only gained a read-back (remappr_kbd_matrix_get_timing).
 *
 * They are the part's own settings (flag ADVANCED: folded away in the UI), set
 * by a config's TBL_PART like any part's; a TBL_LAYER matrix tail from an
 * older config is the lowest config layer (the keyboard hands it over with
 * remappr_part_legacy_set). No app code names the matrix driver. The
 * devicetree poll-period-ms / debounce-*-ms are the values the part settles
 * with (its defaults).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT remappr_kbd_matrix

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include <remappr/kbd_matrix.h>
#include <remappr/off_wake_room.h>
#include <remappr/part_registry.h>

/* ---- what the matrix can do --------------------------------------------------------- */

#define TIMING(_id, _name)                                                                         \
	{.id = (_id), .type = REMAPPR_PART_TYPE_INT, .flags = REMAPPR_PART_FLAG_ADVANCED,           \
	 .unit = REMAPPR_PART_UNIT_MS, .min = 1, .max = UINT16_MAX, .step = 1, .name = (_name)}

static const struct remappr_part_setting rkm_settings[] = {
	TIMING(REMAPPR_SENSOR_SCAN_PERIOD_MS, "Scan period"),
	TIMING(REMAPPR_SENSOR_DEBOUNCE_PRESS_MS, "Press debounce"),
	TIMING(REMAPPR_SENSOR_DEBOUNCE_RELEASE_MS, "Release debounce"),
	TIMING(REMAPPR_SENSOR_SLEEP_SCAN_MS, "Sleep scan period"),
	/* On: a press goes out on the first scan that sees it, and "Press
	 * debounce" is not used. Off: a press waits "Press debounce". */
	{.id = REMAPPR_SENSOR_EAGER_PRESS, .type = REMAPPR_PART_TYPE_BOOL,
	 .flags = REMAPPR_PART_FLAG_ADVANCED, .name = "Eager press"},
};
REMAPPR_PART_SETTINGS_FIT(rkm_settings);

/* Keys wake the device: asleep the matrix scans at its sleep period, so the
 * worst extra latency is that period; the descriptor states the devicetree
 * default (10 ms), the live value is the "Sleep scan period" setting. */
static const struct remappr_part_io rkm_io[] = {
	{.kind = REMAPPR_PART_IO_KEY, .count = 1, .flags = REMAPPR_PART_IO_F_WAKE, .b = 10},
};

static const struct remappr_part_desc rkm_desc = {
	.name = "Key matrix",
	.cls = REMAPPR_SENSOR_CLASS_MATRIX,
	.settings = rkm_settings,
	.setting_count = ARRAY_SIZE(rkm_settings),
	.io = rkm_io,
	.io_count = ARRAY_SIZE(rkm_io),
};

/* ---- the hooks ------------------------------------------------------------------------ */

static bool rkm_ready(const struct device *dev)
{
	return device_is_ready(dev);
}

/* Setting id -> its field in the timing (Dispatch Map). */
static const struct {
	uint8_t id;
	size_t offset;
} timing_fields[] = {
	{REMAPPR_SENSOR_SCAN_PERIOD_MS, offsetof(struct remappr_kbd_matrix_timing, poll_period_ms)},
	{REMAPPR_SENSOR_DEBOUNCE_PRESS_MS, offsetof(struct remappr_kbd_matrix_timing, press_ms)},
	{REMAPPR_SENSOR_DEBOUNCE_RELEASE_MS, offsetof(struct remappr_kbd_matrix_timing, release_ms)},
	{REMAPPR_SENSOR_SLEEP_SCAN_MS, offsetof(struct remappr_kbd_matrix_timing, sleep_poll_ms)},
};

/* The field of @p t that setting @p id is, or NULL. */
static uint16_t *timing_field(struct remappr_kbd_matrix_timing *t, uint8_t id)
{
	for (size_t i = 0; i < ARRAY_SIZE(timing_fields); i++) {
		if (timing_fields[i].id == id) {
			return (uint16_t *)((uint8_t *)t + timing_fields[i].offset);
		}
	}
	return NULL;
}

static int rkm_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	ARG_UNUSED(ch);
	struct remappr_kbd_matrix_timing t;
	const int err = remappr_kbd_matrix_get_timing(dev, &t);
	const uint16_t *field = timing_field(&t, id);

	if (err != 0) {
		return err;
	}
	if (id == REMAPPR_SENSOR_EAGER_PRESS) {
		*value = t.eager_press ? 1 : 0;
		return 0;
	}
	if (field == NULL) {
		return -EINVAL;
	}
	*value = *field;
	return 0;
}

/* Values arrive checked against the descriptor (1..65535), so none is the
 * driver's 0 = devicetree default; remappr_part_reset puts the default back. */
static int rkm_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value, int32_t *applied)
{
	ARG_UNUSED(ch);

	if (id == REMAPPR_SENSOR_EAGER_PRESS) {
		const int err = remappr_kbd_matrix_set_press_mode(
			dev, value != 0 ? REMAPPR_KBD_PRESS_EAGER : REMAPPR_KBD_PRESS_DEFER);

		if (err != 0) {
			return err;
		}
		*applied = (value != 0) ? 1 : 0;
		return 0;
	}

	struct remappr_kbd_matrix_timing t;
	int err = remappr_kbd_matrix_get_timing(dev, &t);
	uint16_t *field = timing_field(&t, id);

	if (err != 0) {
		return err;
	}
	if (field == NULL) {
		return -EINVAL;
	}
	*field = (uint16_t)value;
	if (id == REMAPPR_SENSOR_SCAN_PERIOD_MS) {
		err = remappr_kbd_matrix_set_poll_period(dev, t.poll_period_ms);
	} else if (id == REMAPPR_SENSOR_SLEEP_SCAN_MS) {
		err = remappr_kbd_matrix_set_sleep_poll(dev, t.sleep_poll_ms);
	} else {
		err = remappr_kbd_matrix_set_debounce(dev, t.press_ms, t.release_ms);
	}
	if (err != 0) {
		return err;
	}
	*applied = value;
	return 0;
}

static int rkm_power(const struct device *dev, enum remappr_power_level level)
{
	return remappr_kbd_matrix_set_sleep(dev, level >= REMAPPR_POWER_SLEEP);
}

/* Power off: the sense lines wake the device, the drive lines are held
 * active so a key pulls its sense line (the chip's wake backend decides
 * whether it can: some chips cannot hold outputs through off). */
static int rkm_off_wake(const struct device *dev, struct remappr_part_off_wake *w)
{
	struct remappr_kbd_matrix_off_pins p;
	int err = remappr_kbd_matrix_off_pins(dev, &p);

	if (err != 0) {
		return err;
	}
	*w = (struct remappr_part_off_wake){.wake = p.sense, .wake_count = p.num_sense,
					     .hold = p.drive, .hold_count = p.num_drive};
	return 0;
}

static int rkm_prepare_off(const struct device *dev)
{
	return remappr_kbd_matrix_prepare_off(dev);
}

static void rkm_cancel_off(const struct device *dev)
{
	remappr_kbd_matrix_cancel_off(dev);
}

static const struct remappr_part_api rkm_api = {
	.ready = rkm_ready,
	.get = rkm_get,
	.set = rkm_set,
	.power = rkm_power,
	.off_wake = rkm_off_wake,
	.prepare_off = rkm_prepare_off,
	.cancel_off = rkm_cancel_off,
};

/* ---- one registry entry per matrix on the board ---------------------------------------- */

/* Its power-off room: one input and its sense lines (rkm_off_wake), the
 * columns when it drives rows (diode-direction row2col), else the rows. */
#define RKM_SENSE_COUNT(n)                                                                         \
	COND_CODE_1(DT_INST_ENUM_IDX(n, diode_direction), (DT_INST_PROP_LEN(n, col_gpios)),         \
		    (DT_INST_PROP_LEN(n, row_gpios)))

#define RKM_PART(n)                                                                                \
	REMAPPR_PART_DEFINE(kbd_matrix_part_##n, .desc = &rkm_desc,                                \
			    .dev = DEVICE_DT_INST_GET(n), .api = &rkm_api);                        \
	REMAPPR_OFF_WAKE_ROOM(kbd_matrix_part_##n, 1, RKM_SENSE_COUNT(n));

DT_INST_FOREACH_STATUS_OKAY(RKM_PART)
