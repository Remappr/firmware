// Pattern check: no GoF pattern (-) — rejected — ztest cases with fake parts; test code only.
/*
 * An image whose parts have no procedure with a result (a keyboard: a matrix
 * and a battery). CONFIG_REMAPPR_PART_RESULTS stays off, as no adapter here
 * selects it, so the part-results store is not linked: the subsystem starts
 * without a settings scan, moves and marks nothing, and stores nothing.
 * Each part still has its own state, allocated by its REMAPPR_PART_DEFINE.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>

#include <dt-bindings/remappr/sensor.h>
#include <remappr/part.h>
#include <remappr/part_registry.h>

BUILD_ASSERT(!IS_ENABLED(CONFIG_REMAPPR_PART_RESULTS),
	     "no part here has a result, so nothing selects the results store");

/* The store's entry points, weak: they resolve to NULL when part_store.c is
 * not in the image. */
extern void part_store_load(void) __attribute__((weak));
extern void part_store_save(uint8_t i, uint8_t ch, uint8_t proc) __attribute__((weak));

/* ---- fake parts: a battery and a matrix, no procedures --------------------- */

static int f_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	ARG_UNUSED(id);
	*value = 0;
	return 0;
}

static int f_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
		 int32_t *applied)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	ARG_UNUSED(id);
	*applied = value;
	return 0;
}

static bool f_ready(const struct device *dev)
{
	ARG_UNUSED(dev);
	return true;
}

static const struct remappr_part_api plain_api = {
	.ready = f_ready, .get = f_get, .set = f_set,
};

static const struct remappr_part_desc batt_desc = {
	.name = "Battery", .cls = REMAPPR_SENSOR_CLASS_BATTERY, .model_id = 0,
};
static const struct remappr_part_desc matrix_desc = {
	.name = "Matrix", .cls = REMAPPR_SENSOR_CLASS_MATRIX, .model_id = 0,
};

static const struct device batt_dev = {.name = "batt"};
static const struct device matrix_dev = {.name = "matrix"};

REMAPPR_PART_DEFINE(a_battery, .desc = &batt_desc, .dev = &batt_dev, .api = &plain_api);
REMAPPR_PART_DEFINE(b_matrix, .desc = &matrix_desc, .dev = &matrix_dev, .api = &plain_api);

/* ---- the store, read back -------------------------------------------------- */

static int probe_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		    void *param)
{
	bool *found = param;

	ARG_UNUSED(len);
	ARG_UNUSED(read_cb);
	ARG_UNUSED(cb_arg);
	if (key == NULL || key[0] == '\0') {
		*found = true;
	}
	return 0;
}

static int count_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		    void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(len);
	ARG_UNUSED(read_cb);
	ARG_UNUSED(cb_arg);
	(*(int *)param)++;
	return 0;
}

/* How many keys the store holds under @p subtree. */
static int keys_under(const char *subtree)
{
	int n = 0;

	zassert_ok(settings_load_subtree_direct(subtree, count_cb, &n));
	return n;
}

static bool stored(const char *key)
{
	bool found = false;

	zassert_ok(settings_load_subtree_direct(key, probe_cb, &found));
	return found;
}

/* Keys an older firmware, or another image on this flash, left behind. */
static const char *const KEYS[] = {
	"remappr/part/0/0/1", "remappr/sensor/1/1", "remappr/part/1-0-0/0/1",
	"remappr/part/moved",
};

static void *setup(void)
{
	static const uint8_t v[2] = {0x11, 0x22};

	zassert_ok(settings_subsys_init());
	ARRAY_FOR_EACH(KEYS, k) {
		(void)settings_delete(KEYS[k]);
	}
	for (size_t k = 0; k + 1U < ARRAY_SIZE(KEYS); k++) {
		zassert_ok(settings_save_one(KEYS[k], v, sizeof(v)));
	}
	zassert_ok(remappr_part_start());
	return NULL;
}

ZTEST_SUITE(part_no_results, NULL, setup, NULL, NULL, NULL);

/* ---- the cases ------------------------------------------------------------- */

ZTEST(part_no_results, test_the_results_store_is_not_linked)
{
	zassert_is_null(part_store_load, "part_store.c is in the image");
	zassert_is_null(part_store_save, "part_store.c is in the image");
}

ZTEST(part_no_results, test_start_moves_and_marks_nothing)
{
	zassert_true(stored("remappr/part/0/0/1"), "an index key is left as it was");
	zassert_true(stored("remappr/sensor/1/1"), "a key from before channels too");
	zassert_true(stored("remappr/part/1-0-0/0/1"), "and a part-id key");
	zassert_false(stored("remappr/part/moved"), "no moved marker is written");
}

ZTEST(part_no_results, test_a_result_save_stores_nothing)
{
	const int before = keys_under("remappr/part");

	remappr_part_result_save(0, 0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION);
	remappr_part_result_save(1, 0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION);
	zassert_equal(keys_under("remappr/part"), before, "no key written or dropped");
}

ZTEST(part_no_results, test_each_part_has_its_own_state)
{
	zassert_equal(remappr_part_count(), 2);

	struct remappr_part_slot *a = remappr_part_at(0)->state;
	struct remappr_part_slot *b = remappr_part_at(1)->state;

	zassert_not_null(a);
	zassert_not_null(b);
	zassert_not_equal(a, b, "one state per REMAPPR_PART_DEFINE");
	zassert_true(a->settled && b->settled, "both settled at start");
}
