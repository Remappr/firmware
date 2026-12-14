/*
 * Power settings (TBL_POWER) on native_sim: an absent table sets nothing, set
 * fields decode, clear fields read zero, 0 means "never", out-of-range values
 * are refused, and the timeouts fall back to the defaults field by field.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/power.h>

#include "blob_builder.h"

static struct bb b;

static int decode(const struct bb_power *p, struct remappr_power_settings *out)
{
	bb_init(&b);
	if (p != NULL) {
		bb_power(&b, p);
	}
	bb_finalize(&b, 1, 1, 1);
	return remappr_config_decode_power(b.buf, b.len, out);
}

#define SET_ALL (REMAPPR_POWER_SET_IDLE | REMAPPR_POWER_SET_SLEEP | REMAPPR_POWER_SET_OFF)

ZTEST(power_decode, test_absent_sets_nothing)
{
	struct remappr_power_settings out = {.set = 0xFFFF};

	zassert_equal(decode(NULL, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, 0);

	struct remappr_power_timeouts t = remappr_power_settings_timeouts(&out);

	zassert_equal(t.idle_ms, REMAPPR_POWER_IDLE_MS_DEFAULT);
	zassert_equal(t.sleep_ms, REMAPPR_POWER_SLEEP_MS_DEFAULT);
	zassert_equal(t.off_ms, REMAPPR_POWER_OFF_MS_DEFAULT);
}

ZTEST(power_decode, test_all_fields)
{
	const struct bb_power p = {
		.set = SET_ALL, .idle_ms = 3000, .sleep_ms = 600000, .off_ms = 7200000,
	};
	struct remappr_power_settings out;

	zassert_equal(decode(&p, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, SET_ALL);
	zassert_equal(out.t.idle_ms, 3000);
	zassert_equal(out.t.sleep_ms, 600000);
	zassert_equal(out.t.off_ms, 7200000);
}

ZTEST(power_decode, test_zero_is_never_and_valid)
{
	const struct bb_power p = {.set = SET_ALL};
	struct remappr_power_settings out;

	zassert_equal(decode(&p, &out), REMAPPR_CONFIG_OK);

	struct remappr_power_timeouts t = remappr_power_settings_timeouts(&out);

	zassert_equal(t.idle_ms, 0);
	zassert_equal(t.sleep_ms, 0, "set to never, not the default");
	zassert_equal(t.off_ms, 0);
}

ZTEST(power_decode, test_clear_field_keeps_default)
{
	/* Only sleep set; the other bytes hold junk, some out of range. */
	const struct bb_power p = {
		.set = REMAPPR_POWER_SET_SLEEP, .idle_ms = 1, .sleep_ms = 20000, .off_ms = 5,
	};
	struct remappr_power_settings out;

	zassert_equal(decode(&p, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.t.idle_ms, 0);
	zassert_equal(out.t.off_ms, 0);

	struct remappr_power_timeouts t = remappr_power_settings_timeouts(&out);

	zassert_equal(t.idle_ms, REMAPPR_POWER_IDLE_MS_DEFAULT);
	zassert_equal(t.sleep_ms, 20000);
	zassert_equal(t.off_ms, REMAPPR_POWER_OFF_MS_DEFAULT);
}

ZTEST(power_decode, test_out_of_range_refused)
{
	struct remappr_power_settings out;
	const struct bb_power short_idle = {.set = REMAPPR_POWER_SET_IDLE, .idle_ms = 999};
	const struct bb_power long_sleep = {.set = REMAPPR_POWER_SET_SLEEP,
					    .sleep_ms = REMAPPR_POWER_SLEEP_MS_MAX + 1};
	const struct bb_power short_off = {.set = REMAPPR_POWER_SET_OFF, .off_ms = 59999};

	zassert_equal(decode(&short_idle, &out), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(out.set, 0, "refused leaves nothing set");
	zassert_equal(decode(&long_sleep, &out), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(decode(&short_off, &out), REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(power_decode, test_wire_bytes_pinned)
{
	/* The client compiler's golden test checks the same 16 bytes. */
	const uint8_t want[REMAPPR_POWER_SETTINGS_LEN] = {
		0x03, 0x00, 0x00, 0x00, 0x88, 0x13, 0x00, 0x00,
		0xe0, 0x93, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
	};
	struct remappr_power_settings out;

	zassert_true(remappr_power_settings_get(want, &out));
	zassert_equal(out.set, REMAPPR_POWER_SET_IDLE | REMAPPR_POWER_SET_SLEEP);
	zassert_equal(out.t.idle_ms, 5000);
	zassert_equal(out.t.sleep_ms, 300000);
}

ZTEST_SUITE(power_decode, NULL, NULL, NULL, NULL, NULL);
