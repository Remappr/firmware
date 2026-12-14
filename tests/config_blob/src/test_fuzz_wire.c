/*
 * Robustness / fuzz suite for the host-reachable wire codecs outside the blob:
 * the DISPLAY_DATA body a node decodes (lib/ui/feedback/display) and the PART
 * namespace (lib/parts/settings): the values a host sets, the TBL_PART entries
 * a config names, and every reply encoder with the host's paging index /
 * channel and a reply buffer of any size. Nothing may write past the buffer it
 * was given, and every answer stays inside its documented set.
 *
 * Deterministic LCG, like test_fuzz.c, so a failure reproduces.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest fuzz cases, one assertion group per codec

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/display.h>
#include <remappr/part.h>

#include "../../part_settings/src/fixture.h"

static uint32_t rng;

static uint32_t next(void)
{
	rng = rng * 1664525U + 1013904223U;
	return rng >> 8;
}

static int32_t next_value(void)
{
	/* Mostly near a setting's range, sometimes the int32 edges. */
	static const int32_t edges[] = {INT32_MIN, INT32_MIN + 1, -1, 0, 1, INT32_MAX - 1,
					INT32_MAX};

	return ((next() & 7U) == 0U) ? edges[next() % ARRAY_SIZE(edges)]
				     : (int32_t)(next() % 60000U) - 30000;
}

/* ---- DISPLAY_DATA ------------------------------------------------------------ */

ZTEST(wire_fuzz, test_display_data_decode)
{
	uint8_t in[REMAPPR_DISPLAY_WIRE_MIN + REMAPPR_DISPLAY_TEXT_MAX + 8];
	uint8_t out[sizeof(in)];

	rng = 0xD15B1A7U;
	for (int iter = 0; iter < 20000; iter++) {
		const size_t len = next() % (sizeof(in) + 1U);
		struct remappr_display_data d;

		for (size_t i = 0; i < len; i++) {
			in[i] = (uint8_t)next();
		}
		/* Half the time a plausible header, so the text path runs. */
		if (len >= REMAPPR_DISPLAY_WIRE_MIN && (next() & 1U)) {
			in[0] = (uint8_t)(next() % (REMAPPR_DISPLAY_SLOTS + 1U));
			in[2] = (uint8_t)(next() % (REMAPPR_DISPLAY_TEXT_MAX + 4U));
		}

		const int rc = remappr_display_decode(in, len, &d);

		zassert_true(rc == 0 || rc == -EINVAL || rc == -ENOSPC, "rc=%d", rc);
		if (rc != 0) {
			continue;
		}
		zassert_true(d.slot < REMAPPR_DISPLAY_SLOTS);
		zassert_true(d.len <= REMAPPR_DISPLAY_TEXT_MAX);
		zassert_true(REMAPPR_DISPLAY_WIRE_MIN + d.len <= len, "text past the body");

		/* What decoded encodes back to the same bytes. */
		const int n = remappr_display_encode(&d, out, sizeof(out));

		zassert_equal(n, (int)(REMAPPR_DISPLAY_WIRE_MIN + d.len));
		zassert_mem_equal(out, in, (size_t)n);
	}
}

/* ---- PART values and TBL_PART entries --------------------------------------- */

static const struct remappr_part_desc *const parts[] = {&fx_desc, &fx_bare};

ZTEST(wire_fuzz, test_part_values)
{
	rng = 0x5E771265U;
	for (int iter = 0; iter < 20000; iter++) {
		const struct remappr_part_setting *s = &fx_settings[next() % ARRAY_SIZE(fx_settings)];
		const int32_t v = next_value();
		const int rc = remappr_part_value_check(s, v);

		zassert_true(rc == 0 || rc == -EINVAL, "rc=%d", rc);
		(void)remappr_part_value_gated(s, v);
		if (s->type != REMAPPR_PART_TYPE_INT) {
			continue;
		}

		const int32_t snapped = remappr_part_value_snap(s, v);

		zassert_true(snapped >= s->min && snapped <= s->max, "%d snapped to %d", v,
			     snapped);
		zassert_ok(remappr_part_value_check(s, snapped), "a snapped value is valid");
	}
}

ZTEST(wire_fuzz, test_part_entries_check)
{
	struct remappr_part_entry e[8];

	rng = 0xE7781E5U;
	for (int iter = 0; iter < 20000; iter++) {
		const uint16_t n = (uint16_t)(next() % (ARRAY_SIZE(e) + 1U));

		for (uint16_t i = 0; i < n; i++) {
			/* Mostly real parts and settings, so the deeper checks run. */
			e[i].sensor = (uint8_t)(next() % 3U);
			e[i].id = (next() & 3U) ? fx_settings[next() % ARRAY_SIZE(fx_settings)].id
						: (uint8_t)next();
			e[i].ch = (uint8_t)((next() & 3U) ? 0U : next());
			e[i].value = next_value();
		}

		const int rc = remappr_part_entries_check(e, n, parts,
							  (uint8_t)(next() % (ARRAY_SIZE(parts) + 1U)));

		zassert_true(rc == REMAPPR_CONFIG_OK || rc == REMAPPR_CONFIG_ERR_REFERENCE ||
				     rc == REMAPPR_CONFIG_ERR_BOUNDS,
			     "rc=%d", rc);
	}
}

/* ---- PART reply encoders: any cap, any paging index, never past the buffer --- */

#define REPLY_MAX 96U
#define CANARY    0xA5U

static uint8_t reply[REPLY_MAX + 16U];

static size_t arm(void)
{
	const size_t cap = next() % (REPLY_MAX + 1U);

	memset(reply, CANARY, sizeof(reply));
	return cap;
}

static void assert_inside(int rc, size_t cap, uint16_t len, const char *what)
{
	zassert_true(rc == 0 || rc == -ENOSPC, "%s rc=%d", what, rc);
	for (size_t i = cap; i < sizeof(reply); i++) {
		zassert_equal(reply[i], CANARY, "%s wrote byte %zu past cap %zu", what, i, cap);
	}
	if (rc == 0) {
		zassert_true(len <= cap, "%s len %u past cap %zu", what, len, cap);
	}
}

static void enc_sensors(void)
{
	const size_t cap = arm();
	uint16_t len = 0;
	const int rc = remappr_part_enc_sensors(parts, ARRAY_SIZE(parts), (uint8_t)next(), reply,
						cap, &len);

	assert_inside(rc, cap, len, "sensors");
}

static void enc_setting(void)
{
	const size_t cap = arm();
	uint16_t len = 0;
	const struct remappr_part_setting *s = &fx_settings[next() % ARRAY_SIZE(fx_settings)];
	const int rc = remappr_part_enc_setting(s, (uint8_t)next(), next_value(), next_value(),
						reply, cap, &len);

	assert_inside(rc, cap, len, "setting");
}

static void enc_io(void)
{
	const size_t cap = arm();
	uint16_t len = 0;
	const int rc = remappr_part_enc_io(parts[next() % ARRAY_SIZE(parts)], (uint8_t)next(),
					   reply, cap, &len);

	assert_inside(rc, cap, len, "io");
}

static void enc_suggestions(void)
{
	struct remappr_part_suggestion sg[REMAPPR_PART_SUGGEST_MAX];
	const uint8_t n = (uint8_t)(next() % (REMAPPR_PART_SUGGEST_MAX + 1U));
	const size_t cap = arm();
	uint16_t len = 0;

	for (uint8_t i = 0; i < n; i++) {
		sg[i] = (struct remappr_part_suggestion){.id = (uint8_t)next(), .value = next_value()};
	}

	const int rc = remappr_part_enc_suggestions(sg, n, reply, cap, &len);

	assert_inside(rc, cap, len, "suggestions");
}

static void enc_procedure(void)
{
	const size_t cap = arm();
	uint16_t len = 0;
	const int rc = remappr_part_enc_procedure(&fx_procedures[0], reply, cap, &len);

	assert_inside(rc, cap, len, "procedure");
}

static void enc_status(void)
{
	const struct remappr_part_status st = {
		.state = (uint8_t)next(), .phase = (uint8_t)next(), .progress = (uint16_t)next(),
		.total = (uint16_t)next(), .result = (uint8_t)next(), .flags = (uint8_t)next(),
	};
	const size_t cap = arm();
	uint16_t len = 0;
	const int rc = remappr_part_enc_status(&st, reply, cap, &len);

	assert_inside(rc, cap, len, "status");
}

static void enc_metrics(void)
{
	const int32_t values[] = {next_value(), next_value()};
	const size_t cap = arm();
	uint16_t len = 0;
	const int rc = remappr_part_enc_metrics(&fx_desc, values, reply, cap, &len);

	assert_inside(rc, cap, len, "metrics");
}

static void enc_applied(void)
{
	const size_t cap = arm();
	uint16_t len = 0;
	const int rc = remappr_part_enc_applied(next_value(), reply, cap, &len);

	assert_inside(rc, cap, len, "applied");
}

/* Reply encoder under test (Dispatch Map). */
static void (*const encoders[])(void) = {
	enc_sensors, enc_setting,   enc_io,      enc_suggestions,
	enc_procedure, enc_status, enc_metrics, enc_applied,
};

ZTEST(wire_fuzz, test_part_reply_encoders)
{
	rng = 0x9A27E5U;
	for (int iter = 0; iter < 40000; iter++) {
		encoders[next() % ARRAY_SIZE(encoders)]();
	}
}

ZTEST_SUITE(wire_fuzz, NULL, NULL, NULL, NULL, NULL);
