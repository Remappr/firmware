/*
 * Capability registry tests (§4): the pure bitmask model and the caps-aware
 * blob validator (a TBL_RGB blob needs REMAPPR_CAP_RGB on the board).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "blob_builder.h"
#include <remappr/capabilities.h>
#include <zephyr/ztest.h>

#define U_A_USAGE 0x04

static const uint16_t two_idx[2] = {0, 0};

/* Minimal well-formed blob: 1 layer × 2 positions, 1 KEY behavior. */
static void build_min(struct bb *b)
{
	bb_init(b);
	bb_layer(b, 1, 2, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A_USAGE, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, two_idx, 2);
}

/* As build_min, plus a per-key RGB table (demands REMAPPR_CAP_RGB). */
static void build_min_rgb(struct bb *b)
{
	static const uint8_t colors[1 * 2 * 3] = {0};

	build_min(b);
	bb_rgb(b, 1, 2, false, colors);
}

/* As build_min, plus a mouse table with a sensor cpi (demands
 * REMAPPR_CAP_POINTER — it binds a physical pointing device). */
static void build_min_mouse(struct bb *b)
{
	build_min(b);
	bb_mouse(b, 1600, 0, 0, NULL, 0);
}

/* ---- model ---------------------------------------------------------------- */

/* The bits are a wire ABI (GET_PERSONALITY_MAP hw_caps, mirrored in the app):
 * pin the ones the input-layout plan added (§1) so a renumber fails here. */
ZTEST(capabilities, test_bit_values_are_frozen)
{
	zassert_equal(REMAPPR_CAP_FLASH_STORAGE, 1u << 16);
	zassert_equal(REMAPPR_CAP_ANALOG_AXES, 1u << 17);
	zassert_equal(REMAPPR_CAP_HID_GAMEPAD, 1u << 24);
}

ZTEST(capabilities, test_has_and_set)
{
	struct remappr_capabilities caps = {0};

	zassert_false(remappr_caps_has(&caps, REMAPPR_CAP_RGB));
	remappr_caps_set(&caps, REMAPPR_CAP_RGB | REMAPPR_CAP_USB_HID);
	zassert_true(remappr_caps_has(&caps, REMAPPR_CAP_RGB));
	zassert_true(remappr_caps_has(&caps, REMAPPR_CAP_RGB | REMAPPR_CAP_USB_HID));
	zassert_false(remappr_caps_has(&caps, REMAPPR_CAP_RGB | REMAPPR_CAP_BLE));

	remappr_caps_clear(&caps, REMAPPR_CAP_RGB);
	zassert_false(remappr_caps_has(&caps, REMAPPR_CAP_RGB));
	zassert_true(remappr_caps_has(&caps, REMAPPR_CAP_USB_HID));
}

ZTEST(capabilities, test_satisfies_and_missing)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_USB_HID | REMAPPR_CAP_RGB};
	struct remappr_capabilities need_ok = {.bits = REMAPPR_CAP_RGB};
	struct remappr_capabilities need_bad = {.bits = REMAPPR_CAP_RGB | REMAPPR_CAP_BLE};

	zassert_true(remappr_caps_satisfies(&board, &need_ok));
	zassert_equal(remappr_caps_missing(&board, &need_ok), 0U);

	zassert_false(remappr_caps_satisfies(&board, &need_bad));
	zassert_equal(remappr_caps_missing(&board, &need_bad), (uint32_t)REMAPPR_CAP_BLE);
}

/* ---- caps-aware blob validation ------------------------------------------- */

ZTEST(capabilities, test_validate_no_hardware_table_any_board)
{
	struct bb b;
	struct remappr_blob_header h;
	struct remappr_capabilities none = {0};

	build_min(&b);
	bb_finalize(&b, 2, 1, 7);

	/* No hardware-demanding table → passes even on a board with no caps. */
	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &none, &h), REMAPPR_CONFIG_OK);
	zassert_equal(h.config_version, 7U);
}

ZTEST(capabilities, test_validate_rgb_requires_rgb_cap)
{
	struct bb b;
	struct remappr_capabilities none = {0};
	struct remappr_capabilities with_rgb = {.bits = REMAPPR_CAP_RGB};

	build_min_rgb(&b);
	bb_finalize(&b, 2, 1, 8);

	/* RGB table present but board has no RGB → rejected. */
	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &none, NULL),
		      REMAPPR_CONFIG_ERR_CAPABILITY);

	/* Same blob, RGB-capable board → accepted. */
	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &with_rgb, NULL),
		      REMAPPR_CONFIG_OK);
}

ZTEST(capabilities, test_validate_mouse_requires_pointer_cap)
{
	struct bb b;
	struct remappr_capabilities none = {0};
	struct remappr_capabilities with_pointer = {.bits = REMAPPR_CAP_POINTER};

	build_min_mouse(&b);
	bb_finalize(&b, 2, 1, 9);

	/* Mouse table sets a cpi → binds a pointer; board without one → rejected. */
	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &none, NULL),
		      REMAPPR_CONFIG_ERR_CAPABILITY);

	/* Same blob, pointer-capable board → accepted. */
	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &with_pointer, NULL),
		      REMAPPR_CONFIG_OK);
}

ZTEST(capabilities, test_validate_slider_table_requires_sliders_cap)
{
	static const uint8_t level[6] = {0, REMAPPR_SLIDER_ANY_LAYER, REMAPPR_SLIDER_KIND_LEVEL,
					 REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, 0, 255};
	struct bb b;
	struct remappr_capabilities none = {0};
	struct remappr_capabilities with_sliders = {.bits = REMAPPR_CAP_SLIDERS};

	build_min(&b);
	bb_sliders_begin(&b, 1);
	bb_slider(&b, level, REMAPPR_SLIDER_BH_NONE, REMAPPR_SLIDER_BH_NONE);
	bb_sliders_end(&b);
	bb_finalize(&b, 2, 1, 9);

	/* A slider binding needs a slider: board without one -> rejected. */
	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &none, NULL),
		      REMAPPR_CONFIG_ERR_CAPABILITY);
	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &with_sliders, NULL),
		      REMAPPR_CONFIG_OK);

	/* An empty slider table demands nothing. */
	build_min(&b);
	bb_sliders_begin(&b, 0);
	bb_sliders_end(&b);
	bb_finalize(&b, 2, 1, 9);
	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &none, NULL), REMAPPR_CONFIG_OK);
}

ZTEST(capabilities, test_validate_mouse_header_only_needs_nothing)
{
	struct bb b;
	struct remappr_capabilities none = {0};

	/* A mouse table with no cpi and no accel points (auto-layer timeout only)
	 * binds no pointer hardware, so it passes on a board with no caps. */
	build_min(&b);
	bb_mouse(&b, 0, 500, 0, NULL, 0);
	bb_finalize(&b, 2, 1, 9);

	zassert_equal(remappr_caps_validate_blob(b.buf, b.len, &none, NULL),
		      REMAPPR_CONFIG_OK);
}

ZTEST(capabilities, test_validate_propagates_structural_error)
{
	uint8_t tiny[8] = {0};
	struct remappr_capabilities none = {0};

	/* A structurally broken blob fails with the codec's own error, not caps. */
	zassert_equal(remappr_caps_validate_blob(tiny, sizeof(tiny), &none, NULL),
		      REMAPPR_CONFIG_ERR_TRUNCATED);
}

ZTEST_SUITE(capabilities, NULL, NULL, NULL, NULL, NULL);
