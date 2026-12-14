/*
 * Robustness / fuzz suite (§35): the validator and decoder are the only
 * attacker-reachable config parsers, so they must never crash or read out of
 * bounds on malformed input. Deterministic pseudo-random generator (no
 * Math.random — native_sim builds must be reproducible).
 *
 * A libFuzzer harness can target remappr_blob_validate / decode directly; this
 * suite is the always-on CI smoke version of that.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#include <remappr/part.h>
#include <remappr/power.h>
#include <remappr/screen.h>

/* The part-settings suite's sensor descriptors (entries check targets). */
#include "../../part_settings/src/fixture.h"

#define U_A 0x04

static struct remappr_behavior g_behaviors[16];
static struct remappr_behavior g_cells[64];
static struct remappr_combo g_combos[8];
static uint16_t g_combo_pos[32];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors, .behaviors_cap = 16,
	.cells = g_cells, .cells_cap = 64,
	.combos = g_combos, .combos_cap = 8,
	.combo_positions = g_combo_pos, .combo_positions_cap = 32,
};

/* Deterministic LCG (Numerical Recipes constants). */
static uint32_t rng_state;

static uint32_t rng_next(void)
{
	rng_state = rng_state * 1664525U + 1013904223U;
	return rng_state;
}

static bool result_in_range(int rc)
{
	return rc <= REMAPPR_CONFIG_OK && rc >= REMAPPR_CONFIG_ERR_REFERENCE;
}

ZTEST(blob_fuzz, test_random_buffers_never_crash)
{
	static uint8_t buf[512];
	struct remappr_keymap km;
	struct remappr_blob_header h;

	rng_state = 0x12345678U;
	for (int iter = 0; iter < 20000; iter++) {
		uint32_t len = rng_next() % (sizeof(buf) + 1U);

		for (uint32_t i = 0; i < len; i++) {
			buf[i] = (uint8_t)(rng_next() >> 16);
		}

		int rc = remappr_blob_validate(buf, len, &h);

		zassert_true(result_in_range(rc), "validate rc=%d", rc);

		/* decode() re-validates internally, so it is safe on junk too. */
		int dc = remappr_config_decode_keymap(buf, len, &pools, &km);

		zassert_true(result_in_range(dc), "decode rc=%d", dc);
	}
}

/* Build a known-good blob, then flip each byte in turn: must stay safe and,
 * for almost every flip, fail validation (CRC or framing). */
ZTEST(blob_fuzz, test_bitflip_mutations)
{
	struct bb good;
	struct remappr_keymap km;
	static const uint16_t binds[3] = {1, 0, 0};

	bb_init(&good);
	bb_layer(&good, 1, 3, 200, 0);
	bb_behaviors_begin(&good, 2);
	bb_behavior(&good, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(&good, REMAPPR_BH_MOD_TAP, 0, 0, U_A, REMAPPR_MOD_LSHIFT,
		    200, 0, 0);
	bb_behaviors_end(&good);
	bb_bindings(&good, binds, 3);
	bb_finalize(&good, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(good.buf, good.len, &pools,
						   &km),
		      REMAPPR_CONFIG_OK, "baseline decodes");

	int accepted_mutations = 0;

	for (uint32_t i = 0; i < good.len; i++) {
		for (int bit = 0; bit < 8; bit++) {
			struct bb m = good;

			m.buf[i] ^= (uint8_t)(1U << bit);

			int rc = remappr_blob_validate(m.buf, m.len, NULL);

			zassert_true(result_in_range(rc), "validate rc=%d", rc);
			if (rc == REMAPPR_CONFIG_OK) {
				accepted_mutations++;
				/* If still structurally valid, decode must
				 * also stay in-range (never crash). */
				int dc = remappr_config_decode_keymap(
					m.buf, m.len, &pools, &km);
				zassert_true(result_in_range(dc),
					     "decode rc=%d", dc);
			}
		}
	}
	/* CRC32 covers the whole body, so every body/CRC flip fails. Only the
	 * non-CRC'd, non-gated header fields (schema_version, config_version,
	 * and the low bit of min_reader_version) can still validate — a small,
	 * bounded set relative to the ~700 bits in the blob. */
	zassert_true(accepted_mutations < 80,
		     "too many mutations slipped past validation: %d",
		     accepted_mutations);
}

/* ---- every host-written table decoder ----------------------------------------
 *
 * A whole random blob almost never passes the CRC, so the table decoders above
 * the container stay unreached. Here each target's table body is generated or
 * mutated and then wrapped in a CRC-valid blob, so the fuzzing lands in the
 * table parser itself. Every decoder must answer a remappr_config_result and,
 * when it accepts, leave what it decoded inside its bounds (the invariants the
 * consumers rely on without re-checking).
 */

#define BODY_MAX 160

static bool config_rc(int rc)
{
	return rc <= REMAPPR_CONFIG_OK && rc >= REMAPPR_CONFIG_ERR_DEVICE;
}

/* ---- targets: one per table, each asserting its decoder's contract ---------- */

static bool fz_power(const struct bb *b)
{
	struct remappr_power_settings s;
	const int rc = remappr_config_decode_power(b->buf, b->len, &s);

	zassert_true(config_rc(rc), "power rc=%d", rc);
	if (rc != REMAPPR_CONFIG_OK) {
		return false;
	}
	zassert_true(remappr_power_ms_ok(s.t.idle_ms, REMAPPR_POWER_IDLE_MS_MIN,
					 REMAPPR_POWER_IDLE_MS_MAX));
	zassert_true(remappr_power_ms_ok(s.t.sleep_ms, REMAPPR_POWER_SLEEP_MS_MIN,
					 REMAPPR_POWER_SLEEP_MS_MAX));
	zassert_true(remappr_power_ms_ok(s.t.off_ms, REMAPPR_POWER_OFF_MS_MIN,
					 REMAPPR_POWER_OFF_MS_MAX));
	return true;
}

static bool fz_joystick(const struct bb *b)
{
	struct remappr_joystick_config cfg;
	const int rc = remappr_config_decode_joystick(b->buf, b->len, &cfg);

	zassert_true(config_rc(rc), "joystick rc=%d", rc);
	return rc == REMAPPR_CONFIG_OK;
}

static const struct remappr_part_desc *const fx_parts[] = {&fx_desc, &fx_bare};

static bool fz_sensor(const struct bb *b)
{
	struct remappr_part_entry e[8];
	const uint16_t cap = (uint16_t)(rng_next() % (ARRAY_SIZE(e) + 1U));
	uint16_t n = 0xFFFF;
	const int rc = remappr_config_decode_sensor(b->buf, b->len, e, cap, &n);

	zassert_true(config_rc(rc), "sensor rc=%d", rc);
	if (rc != REMAPPR_CONFIG_OK) {
		return false;
	}
	zassert_true(n <= cap, "count %u past cap %u", n, cap);

	/* The part check (remappr_part_config_check's core) on what decoded. */
	const int ck = remappr_part_entries_check(e, n, fx_parts, ARRAY_SIZE(fx_parts));

	zassert_true(config_rc(ck), "entries check rc=%d", ck);
	return true;
}

static void fz_display_widget(const struct remappr_screen_view *v, uint8_t i)
{
	struct remappr_screen_widget w;

	remappr_screen_view_widget(v, i, &w);
	if (w.kind == REMAPPR_SCREEN_TEXT) {
		zassert_true((uint32_t)w.arg + w.arg2 <= v->strings_len, "text past the pool");
	}
	if (w.kind == REMAPPR_SCREEN_IMAGE) {
		const uint32_t rows = ((uint32_t)(w.arg2 & 0xFFU) + 7U) / 8U * (w.arg2 >> 8);

		zassert_true(w.arg + rows <= v->bitmaps_len, "image past the pool");
	}
}

static bool fz_display(const struct bb *b)
{
	struct remappr_screen_view v;
	const int rc = remappr_config_display_view(b->buf, b->len, &v);

	zassert_true(config_rc(rc), "display rc=%d", rc);
	if (rc != REMAPPR_CONFIG_OK) {
		return false;
	}
	zassert_true(v.page_count <= REMAPPR_SCREEN_PAGES_MAX);
	zassert_true(v.widget_count <= REMAPPR_SCREEN_WIDGETS_MAX);
	for (uint8_t i = 0; i < v.page_count; i++) {
		struct remappr_screen_page p;

		remappr_screen_view_page(&v, i, &p);
		zassert_true((uint16_t)p.first + p.count <= v.widget_count, "page %u's widgets", i);
	}
	for (uint8_t i = 0; i < v.widget_count; i++) {
		fz_display_widget(&v, i);
	}
	return true;
}

static struct remappr_slider_binding g_sliders[4];

static const struct remappr_config_pools slider_pools = {
	.behaviors = g_behaviors, .behaviors_cap = 16,
	.cells = g_cells, .cells_cap = 64,
	.sliders = g_sliders, .sliders_cap = ARRAY_SIZE(g_sliders),
};

/* TBL_SLIDER decodes with the keymap: 2 layers x 1 position, 2 behaviors. */
static void slider_keymap(struct bb *b)
{
	static const uint16_t binds[2] = {0, 1};

	bb_layer(b, 2, 1, 200, 0);
	bb_behaviors_begin(b, 2);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A + 1, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 2);
}

static bool fz_slider(const struct bb *b)
{
	struct remappr_keymap km;
	const int rc = remappr_config_decode_keymap(b->buf, b->len, &slider_pools, &km);

	zassert_true(config_rc(rc), "slider rc=%d", rc);
	if (rc == REMAPPR_CONFIG_OK) {
		zassert_true(km.num_sliders <= ARRAY_SIZE(g_sliders));
	}

	const int ck = remappr_config_sliders_check(b->buf, b->len, (uint8_t)(rng_next() % 4U));

	zassert_true(config_rc(ck), "sliders check rc=%d", ck);
	return rc == REMAPPR_CONFIG_OK;
}

/* ---- seeds: one known-good body per table (the decode suites' goldens) ----- */

static const uint8_t seed_power[] = {
	0x03, 0x00, 0x00, 0x00,       /* set IDLE | SLEEP */
	0xD0, 0x07, 0x00, 0x00,       /* idle 2 s         */
	0x60, 0xEA, 0x00, 0x00,       /* sleep 60 s       */
	0x00, 0x00, 0x00, 0x00,       /* off never        */
};

static const uint8_t seed_joystick[] = {
	0x04, 0x02,
	0x00, 0x00, 0x00, 0x01, 0x08, 0x05, 0x00, 0x00,
	0x01, 0x01, 0x01, 0x00, 0x08, 0x05, 0x00, 0x00,
};

static const uint8_t seed_sensor[] = {
	0x03, 0x00,
	0x00, 0x10, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00,
	0x00, 0x11, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x00, 0x12, 0x00, 0x00, 0xFB, 0xFF, 0xFF, 0xFF,
};

/* 1 page (part 0, widgets 0..2), TEXT "Hi", VALUE, 8x2 IMAGE. */
static const uint8_t seed_display[] = {
	0x01, 0x03, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x03, 0x00,
	REMAPPR_SCREEN_TEXT, 0, 0, 0, 60, 8, 0, 0, 0x00, 0x00, 0x02, 0x00,
	REMAPPR_SCREEN_VALUE, 0, 0, 8, 60, 16, 0, REMAPPR_SCREEN_SRC_BATTERY, 0, 0, 0, 0,
	REMAPPR_SCREEN_IMAGE, 0, 64, 0, 8, 2, 0, 0, 0x00, 0x00, 0x08, 0x02,
	'H', 'i', 0xFF, 0x81,
};

/* Slider 0 levels the RGB brightness on any layer; slider 1 steps 0/1. */
static const uint8_t seed_slider[] = {
	0x02, 0x00,
	0x00, REMAPPR_SLIDER_ANY_LAYER, REMAPPR_SLIDER_KIND_LEVEL,
	REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, 0, 100, 0xFF, 0xFF, 0xFF, 0xFF,
	0x01, 0x00, REMAPPR_SLIDER_KIND_STEPS, 10, 0, 0, 0x00, 0x00, 0x01, 0x00,
};

struct fuzz_target {
	const char *name;
	uint16_t table;
	uint16_t ver_max;               /* versions tried: 1..ver_max+1  */
	const uint8_t *seed;
	size_t seed_len;
	void (*prefix)(struct bb *b);   /* tables the decoder needs too  */
	bool (*check)(const struct bb *b); /* true: accepted */
};

/* Table -> decoder under test (Dispatch Map). */
static const struct fuzz_target targets[] = {
	{"power", REMAPPR_TBL_POWER, 1, seed_power, sizeof(seed_power), NULL, fz_power},
	{"joystick", REMAPPR_TBL_JOYSTICK, 1, seed_joystick, sizeof(seed_joystick), NULL,
	 fz_joystick},
	{"sensor", REMAPPR_TBL_SENSOR, 2, seed_sensor, sizeof(seed_sensor), NULL, fz_sensor},
	{"display", REMAPPR_TBL_DISPLAY, 1, seed_display, sizeof(seed_display), NULL,
	 fz_display},
	{"slider", REMAPPR_TBL_SLIDER, 1, seed_slider, sizeof(seed_slider), slider_keymap,
	 fz_slider},
};

/* ---- mutators (Dispatch Map) ------------------------------------------------- */

static size_t mut_flip_bit(uint8_t *p, size_t len)
{
	if (len > 0U) {
		p[rng_next() % len] ^= (uint8_t)(1U << (rng_next() % 8U));
	}
	return len;
}

static size_t mut_random_byte(uint8_t *p, size_t len)
{
	if (len > 0U) {
		p[rng_next() % len] = (uint8_t)(rng_next() >> 16);
	}
	return len;
}

static size_t mut_edge_byte(uint8_t *p, size_t len)
{
	static const uint8_t edges[] = {0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF};

	if (len > 0U) {
		p[rng_next() % len] = edges[rng_next() % ARRAY_SIZE(edges)];
	}
	return len;
}

static size_t mut_resize(uint8_t *p, size_t len)
{
	const size_t n = rng_next() % (BODY_MAX + 1U);

	for (size_t i = len; i < n; i++) {
		p[i] = (uint8_t)(rng_next() >> 16);
	}
	return n;
}

static size_t (*const mutators[])(uint8_t *p, size_t len) = {
	mut_flip_bit, mut_random_byte, mut_edge_byte, mut_resize,
};

/* Wrap @p body as table @p t (version @p ver) in a CRC-valid blob. */
static void wrap(struct bb *b, const struct fuzz_target *t, uint16_t ver, const uint8_t *body,
		 size_t len)
{
	bb_init(b);
	if (t->prefix != NULL) {
		t->prefix(b);
	}
	bb_table_begin(b, t->table, ver);
	for (size_t i = 0; i < len; i++) {
		bb_put8(b, body[i]);
	}
	bb_table_end(b);
	bb_finalize(b, 2, 1, 1);
}

/* @return how many of the @p iters inputs the decoder accepted. */
static int fuzz_target_run(const struct fuzz_target *t, int iters)
{
	static struct bb b;
	uint8_t body[BODY_MAX];
	int accepted = 0;

	/* The seed itself decodes: proves the target reaches its parser. */
	wrap(&b, t, 1, t->seed, t->seed_len);
	zassert_true(t->check(&b), "%s seed refused", t->name);

	for (int iter = 0; iter < iters; iter++) {
		size_t len = t->seed_len;
		const uint16_t ver = (uint16_t)(1U + rng_next() % (t->ver_max + 1U));

		memcpy(body, t->seed, len);
		/* One iteration in four: pure noise instead of a mutated seed. */
		if ((rng_next() & 3U) == 0U) {
			len = mut_resize(body, 0);
		}
		for (uint32_t k = 1U + rng_next() % 4U; k > 0U; k--) {
			len = mutators[rng_next() % ARRAY_SIZE(mutators)](body, len);
		}
		wrap(&b, t, ver, body, len);
		accepted += t->check(&b) ? 1 : 0;
	}
	return accepted;
}

ZTEST(blob_fuzz, test_table_decoders)
{
	rng_state = 0xDEC0DE5U;
	for (size_t i = 0; i < ARRAY_SIZE(targets); i++) {
		const int ok = fuzz_target_run(&targets[i], 6000);

		TC_PRINT("TBL %u (%s): %d of 6000 inputs accepted\n", targets[i].table,
			 targets[i].name, ok);
		/* Some mutants must pass, or only the early refusals were fuzzed. */
		zassert_true(ok > 0, "%s: no mutant accepted", targets[i].name);
	}
}

/* The seeds are what the decode suites call valid: if one stops decoding, the
 * fuzzing above only exercises the early refusals. */
ZTEST(blob_fuzz, test_seeds_decode)
{
	static struct bb b;
	struct remappr_power_settings ps;
	struct remappr_joystick_config jc;
	struct remappr_part_entry e[8];
	uint16_t n;
	struct remappr_screen_view v;
	struct remappr_keymap km;

	wrap(&b, &targets[0], 1, seed_power, sizeof(seed_power));
	zassert_equal(remappr_config_decode_power(b.buf, b.len, &ps), REMAPPR_CONFIG_OK);
	wrap(&b, &targets[1], 1, seed_joystick, sizeof(seed_joystick));
	zassert_equal(remappr_config_decode_joystick(b.buf, b.len, &jc), REMAPPR_CONFIG_OK);
	wrap(&b, &targets[2], 1, seed_sensor, sizeof(seed_sensor));
	zassert_equal(remappr_config_decode_sensor(b.buf, b.len, e, 8, &n), REMAPPR_CONFIG_OK);
	wrap(&b, &targets[3], 1, seed_display, sizeof(seed_display));
	zassert_equal(remappr_config_display_view(b.buf, b.len, &v), REMAPPR_CONFIG_OK);
	zassert_equal(v.widget_count, 3);
	wrap(&b, &targets[4], 1, seed_slider, sizeof(seed_slider));
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &slider_pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_sliders, 2);
}

ZTEST_SUITE(blob_fuzz, NULL, NULL, NULL, NULL, NULL);
