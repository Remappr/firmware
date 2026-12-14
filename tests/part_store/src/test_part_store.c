// Pattern check: no GoF pattern (-) — rejected — ztest cases with fake parts; test code only.
/*
 * Part results in the settings store (subsys/remappr/part/part_store.c): kept
 * under a stable part id, not the part's index, and moved there once from the
 * older index keys. Three fake parts in link order: a battery (index 0, no
 * procedure), a pointer sensor (1, procedure 1) and a two-channel axes part
 * (2, procedure 2) — the mouse whose lift calibration was stored at index 0
 * before the battery part was listed first.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>

#include <dt-bindings/remappr/sensor.h>
#include <remappr/part.h>
#include <remappr/part_registry.h>

#include "part_internal.h"

/* ---- fake parts: what each was handed, what each exports ------------------- */

#define CHANNELS 2U

struct held {
	uint8_t proc;
	uint8_t len;
	uint8_t buf[8];
};

static struct held ptr_held[CHANNELS];
static struct held axes_held[CHANNELS];

static struct held *held_of(const struct device *dev, uint8_t ch);

static int f_import(const struct device *dev, uint8_t ch, uint8_t proc, const uint8_t *buf,
		    size_t len)
{
	struct held *h = held_of(dev, ch);

	if (h == NULL || len > sizeof(h->buf)) {
		return -EINVAL;
	}
	h->proc = proc;
	h->len = (uint8_t)len;
	memcpy(h->buf, buf, len);
	return 0;
}

static int f_export(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t *buf,
		    size_t cap)
{
	const struct held *h = held_of(dev, ch);

	if (h == NULL || h->len == 0U || h->proc != proc) {
		return -ENOENT;
	}
	if (cap < h->len) {
		return -ENOSPC;
	}
	memcpy(buf, h->buf, h->len);
	return h->len;
}

static bool f_ready(const struct device *dev)
{
	ARG_UNUSED(dev);
	return true;
}

static const struct remappr_part_api result_api = {
	.ready = f_ready,
	.result_export = f_export,
	.result_import = f_import,
};
static const struct remappr_part_api plain_api = {.ready = f_ready};

static const struct remappr_part_procedure lift[] = {
	{.id = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION, .phases = 2,
	 .flags = REMAPPR_PART_PROC_HAS_RESULT, .name = "Lift"},
};
static const struct remappr_part_procedure axis_cal[] = {
	{.id = REMAPPR_SENSOR_PROC_AXIS_CALIBRATION, .phases = 2,
	 .flags = REMAPPR_PART_PROC_HAS_RESULT | REMAPPR_PART_PROC_PER_CHANNEL, .name = "Cal"},
};

static const struct remappr_part_desc batt_desc = {
	.name = "Battery", .cls = REMAPPR_SENSOR_CLASS_BATTERY, .model_id = 0,
};
static const struct remappr_part_desc ptr_desc = {
	.name = "PTR", .cls = REMAPPR_SENSOR_CLASS_POINTER, .model_id = 0x3395,
	.procedures = lift, .procedure_count = 1,
};
static const struct remappr_part_desc axes_desc = {
	.name = "Axes", .cls = REMAPPR_SENSOR_CLASS_ANALOG, .model_id = 0, .channels = CHANNELS,
	.procedures = axis_cal, .procedure_count = 1,
};

static const struct device batt_dev = {.name = "batt"};
static const struct device ptr_dev = {.name = "ptr"};
static const struct device axes_dev = {.name = "axes"};

/* Link order is the entries' names: a_, b_, c_ = index 0, 1, 2. */
REMAPPR_PART_DEFINE(a_battery, .desc = &batt_desc, .dev = &batt_dev, .api = &plain_api);
REMAPPR_PART_DEFINE(b_pointer, .desc = &ptr_desc, .dev = &ptr_dev, .api = &result_api);
REMAPPR_PART_DEFINE(c_axes, .desc = &axes_desc, .dev = &axes_dev, .api = &result_api);

static struct held *held_of(const struct device *dev, uint8_t ch)
{
	if (ch >= CHANNELS) {
		return NULL;
	}
	if (dev == &ptr_dev) {
		return &ptr_held[ch];
	}
	return (dev == &axes_dev) ? &axes_held[ch] : NULL;
}

/* ---- the store, read back -------------------------------------------------- */

struct probe {
	bool found;
	uint8_t buf[8];
	size_t len;
};

static int probe_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		    void *param)
{
	struct probe *p = param;

	if (key != NULL && key[0] != '\0') {
		return 0; /* a deeper key under the one asked for */
	}
	p->found = true;
	p->len = MIN(len, sizeof(p->buf));
	(void)read_cb(cb_arg, p->buf, p->len);
	return 0;
}

static struct probe stored(const char *key)
{
	struct probe p = {0};

	zassert_ok(settings_load_subtree_direct(key, probe_cb, &p));
	return p;
}

static const char *const KEYS[] = {
	"remappr/part/0/0/1",      "remappr/part/1/0/1",       "remappr/part/2/1/2",
	"remappr/part/0/0/9",      "remappr/sensor/1/1",       "remappr/part/1-3395-0/0/1",
	"remappr/part/4-0-0/1/2", "remappr/part/4-0-0/0/2",  "remappr/part/moved",
};

static void before(void *f)
{
	ARG_UNUSED(f);
	ARRAY_FOR_EACH(KEYS, k) {
		(void)settings_delete(KEYS[k]);
	}
	memset(ptr_held, 0, sizeof(ptr_held));
	memset(axes_held, 0, sizeof(axes_held));
}

static void *setup(void)
{
	zassert_ok(settings_subsys_init());
	return NULL;
}

ZTEST_SUITE(part_store, NULL, setup, before, NULL, NULL);

static void put(const char *key, uint8_t a, uint8_t b)
{
	const uint8_t v[2] = {a, b};

	zassert_ok(settings_save_one(key, v, sizeof(v)));
}

/* ---- the cases ------------------------------------------------------------- */

ZTEST(part_store, test_index_key_moves_to_the_only_part_with_the_procedure)
{
	/* Stored when the pointer was part 0; part 0 is the battery now. */
	put("remappr/part/0/0/1", 0x11, 0x22);
	part_store_load();

	zassert_equal(ptr_held[0].len, 2, "the pointer got its lift calibration");
	zassert_equal(ptr_held[0].buf[1], 0x22);
	zassert_true(stored("remappr/part/1-3395-0/0/1").found, "kept under the part id");
	zassert_false(stored("remappr/part/0/0/1").found, "the index key is gone");
}

ZTEST(part_store, test_index_key_stays_with_its_part_when_that_part_has_it)
{
	put("remappr/part/2/1/2", 0x33, 0x44);
	part_store_load();

	zassert_equal(axes_held[1].len, 2, "channel 1 of the axes part");
	zassert_true(stored("remappr/part/4-0-0/1/2").found);
	zassert_false(stored("remappr/part/2/1/2").found);
}

ZTEST(part_store, test_a_result_no_part_takes_is_left_for_another_image)
{
	put("remappr/part/0/0/9", 0x55, 0x66);
	part_store_load();

	zassert_true(stored("remappr/part/0/0/9").found, "untouched");
	zassert_equal(ptr_held[0].len + axes_held[0].len + axes_held[1].len, 0);
}

ZTEST(part_store, test_the_part_id_key_wins_over_an_index_key)
{
	put("remappr/part/1-3395-0/0/1", 0xAA, 0xBB);
	put("remappr/part/1/0/1", 0x01, 0x02);
	part_store_load();

	zassert_equal(ptr_held[0].buf[0], 0xAA, "the newer result");
	struct probe p = stored("remappr/part/1-3395-0/0/1");

	zassert_true(p.found);
	zassert_equal(p.buf[0], 0xAA, "not overwritten by the older key");
	zassert_false(stored("remappr/part/1/0/1").found, "the older key is dropped");
}

ZTEST(part_store, test_a_result_from_before_channels_moves_too)
{
	put("remappr/sensor/1/1", 0x77, 0x88);
	part_store_load();

	zassert_equal(ptr_held[0].buf[0], 0x77);
	zassert_true(stored("remappr/part/1-3395-0/0/1").found);
	zassert_false(stored("remappr/sensor/1/1").found);
}

ZTEST(part_store, test_once_nothing_older_is_left_later_starts_skip_the_move)
{
	put("remappr/sensor/1/1", 0x77, 0x88);
	part_store_load();
	zassert_true(stored("remappr/part/moved").found, "marked once all moved");

	/* An older key that turns up after the mark is not looked for. */
	put("remappr/part/2/1/2", 0x33, 0x44);
	memset(ptr_held, 0, sizeof(ptr_held));
	memset(axes_held, 0, sizeof(axes_held));
	part_store_load();
	zassert_equal(axes_held[1].len, 0, "not moved");
	zassert_true(stored("remappr/part/2/1/2").found, "left as it was");
	zassert_equal(ptr_held[0].buf[0], 0x77, "the moved result still loads");
}

ZTEST(part_store, test_no_mark_while_a_result_waits_for_another_image)
{
	put("remappr/part/0/0/9", 0x55, 0x66);
	part_store_load();
	zassert_false(stored("remappr/part/moved").found, "another image may still take it");

	/* The next start still moves a key it can take. */
	put("remappr/part/2/1/2", 0x33, 0x44);
	part_store_load();
	zassert_equal(axes_held[1].len, 2, "moved on the next start");
	zassert_true(stored("remappr/part/0/0/9").found, "the other image's stays");
}

ZTEST(part_store, test_an_index_key_of_another_part_is_kept_beside_a_newer_result)
{
	/* Index 0 is the battery here, so the pointer takes this only as the
	 * one part with the procedure: on another image on this flash, part 0
	 * may be a part of its own with it. */
	put("remappr/part/1-3395-0/0/1", 0xAA, 0xBB);
	put("remappr/part/0/0/1", 0x01, 0x02);
	part_store_load();

	zassert_equal(ptr_held[0].buf[0], 0xAA, "the newer result");
	zassert_true(stored("remappr/part/0/0/1").found, "not this index's part: kept");
	zassert_false(stored("remappr/part/moved").found, "and so not marked");
}

ZTEST(part_store, test_an_older_key_that_cannot_be_read_is_not_marked_moved)
{
	const uint8_t big[CONFIG_REMAPPR_PART_RESULT_MAX + 1] = {0x11};

	zassert_ok(settings_save_one("remappr/part/1/0/1", big, sizeof(big)));
	part_store_load();
	zassert_true(stored("remappr/part/1/0/1").found, "an index key too long: kept");
	zassert_false(stored("remappr/part/moved").found, "not marked over it");

	zassert_ok(settings_delete("remappr/part/1/0/1"));
	zassert_ok(settings_save_one("remappr/sensor/1/1", big, sizeof(big)));
	part_store_load();
	zassert_true(stored("remappr/sensor/1/1").found, "a key from before channels: kept");
	zassert_false(stored("remappr/part/moved").found, "not marked over it either");
}

ZTEST(part_store, test_save_and_forget_use_the_part_id)
{
	ptr_held[0] = (struct held){.proc = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION, .len = 2,
				    .buf = {0x99, 0x98}};
	part_store_save(1, 0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION);
	zassert_equal(stored("remappr/part/1-3395-0/0/1").buf[0], 0x99);

	part_store_forget(1, 0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION);
	zassert_false(stored("remappr/part/1-3395-0/0/1").found);
}
