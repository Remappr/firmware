/*
 * Firmware-produced golden blobs: what remappr_config_encode_keymap writes for a
 * keymap, locked byte for byte against the files in tests/config_blob/golden/.
 * A fresh device returns this encoder's output, so the host decoders (the TS
 * client copies these files into its tests) must read exactly these bytes:
 * the v3 LAYER timing tail, a v2 MACRO table with a private macro, SUBS,
 * POSHOLD and NAMES.
 *
 * To regenerate after an intended encoder change: run this suite, take the hex
 * it prints for the failing blob and write it to the .bin file
 * (`xxd -r -p in.hex out.bin`), then update the client's copies.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — ztest fixture data plus byte compares; no abstraction needed.

#include <remappr/config_blob.h>
#include <remappr/behavior.h> /* REMAPPR_UNICODE_* */
#include <zephyr/sys/printk.h>
#include <zephyr/ztest.h>

#include <string.h>

static const uint8_t golden_rich[] = {
#include "fw_keymap_rich.bin.inc"
};
static const uint8_t golden_plain[] = {
#include "fw_keymap_plain.bin.inc"
};

/* ---- the rich keymap: 2 layers x 4 positions ----------------------------- */

static const uint16_t rich_trig[2] = {2, 3};

static const struct remappr_macro_step secret_steps[3] = {
	{.op = REMAPPR_MACRO_TAP, .arg = 0x0b},
	{.op = REMAPPR_MACRO_WAIT, .arg = 20},
	{.op = REMAPPR_MACRO_TAP, .arg = 0x0c},
};
static const struct remappr_macro_step shout_steps[3] = {
	{.op = REMAPPR_MACRO_PRESS, .arg = 0xe1},
	{.op = REMAPPR_MACRO_TAP, .arg = 0x04},
	{.op = REMAPPR_MACRO_RELEASE, .arg = 0xe1},
};
static const struct remappr_macro rich_macros[2] = {
	{.steps = secret_steps, .num_steps = 3, .flags = REMAPPR_MACRO_FLAG_PRIVATE},
	{.steps = shout_steps, .num_steps = 3, .flags = 0},
};
static struct remappr_behavior rich_subs[4] = {
	{.type = REMAPPR_BH_KEY, .tap = 0x2f}, /* mod-morph: [ */
	{.type = REMAPPR_BH_KEY, .tap = 0x30}, /* mod-morph: ] */
	{.type = REMAPPR_BH_KEY, .tap = 0x1e}, /* tap-dance: 1 */
	{.type = REMAPPR_BH_KEY, .tap = 0x1f}, /* tap-dance: 2 */
};
static struct remappr_behavior rich_cells[8] = {
	/* layer 0 */
	{.type = REMAPPR_BH_KEY, .tap = 0x04},
	{.type = REMAPPR_BH_MOD_TAP, .flavor = REMAPPR_TH_BALANCED, .tap = 0x05,
	 .hold = REMAPPR_MOD_LSHIFT, .tapping_term_ms = 180, .quick_tap_ms = 120,
	 .require_prior_idle_ms = 150, .flags = REMAPPR_BHF_HOLD_TRIGGER_ON_RELEASE,
	 .trigger_positions = rich_trig, .num_trigger_positions = 2},
	{.type = REMAPPR_BH_LAYER_TAP, .flavor = REMAPPR_TH_HOLD_PREFERRED, .tap = 0x2c,
	 .hold = 1},
	{.type = REMAPPR_BH_KEY, .tap = 0x87}, /* International1 (Ro): a KBD_EXT usage */
	/* layer 1 */
	{.type = REMAPPR_BH_MOD_MORPH, .hold = REMAPPR_MOD_LSHIFT,
	 .flags = REMAPPR_BHF_MORPH_SUPPRESS_MODS, .sub_index = 0, .sub_count = 2},
	{.type = REMAPPR_BH_TAP_DANCE, .tapping_term_ms = 200, .sub_index = 2, .sub_count = 2},
	{.type = REMAPPR_BH_MACRO, .tap = 0},
	{.type = REMAPPR_BH_MACRO, .tap = 1},
};
static const struct remappr_name_entry rich_names[4] = {
	{.name = "secret", .ref = 0, .type = REMAPPR_BH_MACRO},
	{.name = "shout", .ref = 1, .type = REMAPPR_BH_MACRO},
	{.name = "brackets", .ref = 0, .type = REMAPPR_BH_MOD_MORPH},
	{.name = "td12", .ref = 2, .type = REMAPPR_BH_TAP_DANCE},
};

static const struct remappr_keymap rich_km = {
	.cells = rich_cells, .num_layers = 2, .num_positions = 4,
	.subs = rich_subs, .num_subs = 4,
	.macros = rich_macros, .num_macros = 2,
	.names = rich_names, .num_names = 4,
	.default_tapping_term_ms = 200, .release_debounce_ms = 5,
	.press_debounce_ms = 3,
	.matrix_press_debounce_ms = 4, .matrix_release_debounce_ms = 8,
	.caps_word_idle_ms = 2000, .sticky_release_default_ms = 1000,
	.macro_default_wait_ms = 10, .macro_default_tap_ms = 5,
	.matrix_poll_period_ms = 2,
	.mouse_move_step = 12, .mouse_scroll_step = 2,
	.unicode_mode = REMAPPR_UNICODE_LINUX,
};

/* ---- the plain keymap: 1 layer x 3 keys, every timing on its default ----- */

static struct remappr_behavior plain_cells[3] = {
	{.type = REMAPPR_BH_KEY, .tap = 0x04},
	{.type = REMAPPR_BH_KEY, .tap = 0x05},
	{.type = REMAPPR_BH_TRANS},
};

static const struct remappr_keymap plain_km = {
	.cells = plain_cells, .num_layers = 1, .num_positions = 3,
	.default_tapping_term_ms = 200,
};

static void print_hex(const char *name, const uint8_t *b, int n)
{
	printk("golden %s (%d bytes):\n", name, n);
	for (int i = 0; i < n; i++) {
		printk("%02x%s", b[i], (i % 32 == 31) ? "\n" : "");
	}
	printk("\n");
}

static void check_golden(const char *name, const struct remappr_keymap *km, uint32_t version,
			 const uint8_t *golden, size_t golden_len)
{
	uint8_t buf[1024];
	const int n = remappr_config_encode_keymap(km, buf, sizeof(buf), version);

	zassert_true(n > 0, "%s: encode failed: %d", name, n);
	if ((size_t)n != golden_len || memcmp(buf, golden, golden_len) != 0) {
		print_hex(name, buf, n);
	}
	zassert_equal((size_t)n, golden_len, "%s: %d bytes, golden has %zu", name, n,
		      golden_len);
	zassert_mem_equal(buf, golden, golden_len, "%s: differs from the golden", name);

	struct remappr_blob_header h;

	zassert_equal(remappr_blob_validate(golden, golden_len, &h), REMAPPR_CONFIG_OK);
	zassert_equal(h.config_version, version);
}

ZTEST(blob_golden_encode, test_rich_keymap_matches_golden)
{
	check_golden("fw_keymap_rich", &rich_km, 5, golden_rich, sizeof(golden_rich));
}

ZTEST(blob_golden_encode, test_plain_keymap_matches_golden)
{
	check_golden("fw_keymap_plain", &plain_km, 1, golden_plain, sizeof(golden_plain));
}

static struct remappr_behavior p_behaviors[16], p_cells[16], p_subs[8];
static struct remappr_macro p_macros[4];
static struct remappr_macro_step p_msteps[16];
static uint16_t p_trig[8];

/* The rich golden decodes back to the keymap it came from. */
ZTEST(blob_golden_encode, test_rich_golden_decodes)
{
	const struct remappr_config_pools pools = {
		.behaviors = p_behaviors, .behaviors_cap = 16,
		.cells = p_cells, .cells_cap = 16,
		.subs = p_subs, .subs_cap = 8,
		.macros = p_macros, .macros_cap = 4,
		.macro_steps = p_msteps, .macro_steps_cap = 16,
		.trigger_positions = p_trig, .trigger_positions_cap = 8,
	};
	struct remappr_keymap km;

	zassert_equal(remappr_config_decode_keymap(golden_rich, sizeof(golden_rich), &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_layers, 2);
	zassert_equal(km.num_positions, 4);
	zassert_equal(km.caps_word_idle_ms, 2000);
	zassert_equal(km.matrix_poll_period_ms, 2);
	zassert_equal(km.mouse_move_step, 12);
	zassert_equal(km.mouse_scroll_step, 2);
	zassert_equal(km.unicode_mode, REMAPPR_UNICODE_LINUX);
	zassert_equal(km.cells[1].quick_tap_ms, 120);
	zassert_equal(km.cells[1].num_trigger_positions, 2);
	zassert_equal(km.cells[3].tap, 0x87);
	zassert_equal(km.num_macros, 2);
	zassert_equal(km.macros[0].flags, REMAPPR_MACRO_FLAG_PRIVATE);
	zassert_equal(km.macros[1].steps[0].arg, 0xe1);
	zassert_equal(km.num_subs, 4);
}

ZTEST_SUITE(blob_golden_encode, NULL, NULL, NULL, NULL, NULL);
