/*
 * Unit tests for lib/ui/input — the pure shared UI/sensor input normalizer.
 * Drives each primitive with synthetic samples and asserts byte-faithful
 * output against the behaviors lifted from app/keyboard_node + app/mouse.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <remappr/ui_input.h>

ZTEST_SUITE(ui_input, NULL, NULL, NULL, NULL, NULL);

/* ==========================================================================
 * 1. ENCODER
 * ========================================================================== */

ZTEST(ui_input, test_encoder_reset)
{
	struct remappr_ui_encoder enc = {.residual = 99};

	remappr_ui_encoder_reset(&enc);
	zassert_equal(enc.residual, 0);

	/* NULL-safe no-op. */
	remappr_ui_encoder_reset(NULL);
}

ZTEST(ui_input, test_encoder_cpd1_positive)
{
	struct remappr_ui_encoder enc = {0};
	struct remappr_ui_detents out;

	uint32_t ret = remappr_ui_encoder_feed(&enc, 5, 1, &out);

	zassert_equal(ret, 5U);
	zassert_equal(out.steps, 5U);
	zassert_equal(out.dir, REMAPPR_UI_CW);
	zassert_equal(enc.residual, 0); /* divisor==1 leaves residual untouched */
}

ZTEST(ui_input, test_encoder_cpd1_negative)
{
	struct remappr_ui_encoder enc = {0};
	struct remappr_ui_detents out;

	remappr_ui_encoder_feed(&enc, -3, 1, &out);

	zassert_equal(out.steps, 3U);
	zassert_equal(out.dir, REMAPPR_UI_CCW);
	zassert_equal(enc.residual, 0);
}

ZTEST(ui_input, test_encoder_zero_is_cw_zero_steps)
{
	struct remappr_ui_encoder enc = {0};
	struct remappr_ui_detents out;

	/* Today's quirk: V==0 resolves to CW with 0 steps. */
	remappr_ui_encoder_feed(&enc, 0, 1, &out);

	zassert_equal(out.steps, 0U);
	zassert_equal(out.dir, REMAPPR_UI_CW);
}

ZTEST(ui_input, test_encoder_int32_min_no_ub)
{
	struct remappr_ui_encoder enc = {0};
	struct remappr_ui_detents out;

	/* |INT32_MIN| must be produced without evaluating abs(INT32_MIN) or
	 * -INT32_MIN (both UB). */
	remappr_ui_encoder_feed(&enc, INT32_MIN, 1, &out);

	zassert_equal(out.steps, (uint32_t)INT32_MAX + 1u);
	zassert_equal(out.dir, REMAPPR_UI_CCW);
}

ZTEST(ui_input, test_encoder_int32_max)
{
	struct remappr_ui_encoder enc = {0};
	struct remappr_ui_detents out;

	remappr_ui_encoder_feed(&enc, INT32_MAX, 1, &out);

	zassert_equal(out.steps, (uint32_t)INT32_MAX);
	zassert_equal(out.dir, REMAPPR_UI_CW);
}

ZTEST(ui_input, test_encoder_cpd4_accumulates)
{
	struct remappr_ui_encoder enc = {0};
	struct remappr_ui_detents out;

	/* Four +1 counts cross one detent of a 4-counts-per-detent encoder. */
	remappr_ui_encoder_feed(&enc, 1, 4, &out);
	zassert_equal(out.steps, 0U);
	zassert_equal(enc.residual, 1);

	remappr_ui_encoder_feed(&enc, 1, 4, &out);
	zassert_equal(out.steps, 0U);
	zassert_equal(enc.residual, 2);

	remappr_ui_encoder_feed(&enc, 1, 4, &out);
	zassert_equal(out.steps, 0U);
	zassert_equal(enc.residual, 3);

	remappr_ui_encoder_feed(&enc, 1, 4, &out);
	zassert_equal(out.steps, 1U);
	zassert_equal(out.dir, REMAPPR_UI_CW);
	zassert_equal(enc.residual, 0);
}

ZTEST(ui_input, test_encoder_cpd4_remainder_math)
{
	struct remappr_ui_encoder enc = {0};
	struct remappr_ui_detents out;

	/* +6 over a divisor of 4: one whole detent, remainder 2 banked. */
	remappr_ui_encoder_feed(&enc, 6, 4, &out);
	zassert_equal(out.steps, 1U);
	zassert_equal(enc.residual, 2);

	/* +6 more: residual 2+6=8 -> two whole detents, remainder 0. */
	remappr_ui_encoder_feed(&enc, 6, 4, &out);
	zassert_equal(out.steps, 2U);
	zassert_equal(enc.residual, 0);
}

ZTEST(ui_input, test_encoder_cpd4_reversal_discards)
{
	struct remappr_ui_encoder enc = {0};
	struct remappr_ui_detents out;

	remappr_ui_encoder_feed(&enc, 3, 4, &out);
	zassert_equal(out.steps, 0U);
	zassert_equal(enc.residual, 3);

	/* Opposite-sign feed discards the +3 residual first, then accumulates
	 * -1, banking no phantom detent. */
	remappr_ui_encoder_feed(&enc, -1, 4, &out);
	zassert_equal(out.steps, 0U);
	zassert_equal(out.dir, REMAPPR_UI_CCW);
	zassert_equal(enc.residual, -1);
}

ZTEST(ui_input, test_encoder_cpd_le_zero_is_one)
{
	struct remappr_ui_encoder enc0 = {0};
	struct remappr_ui_encoder encn = {0};
	struct remappr_ui_detents o0, on;

	remappr_ui_encoder_feed(&enc0, 5, 0, &o0);
	remappr_ui_encoder_feed(&encn, 5, -5, &on);

	zassert_equal(o0.steps, 5U);
	zassert_equal(on.steps, 5U);
	zassert_equal(enc0.residual, 0);
	zassert_equal(encn.residual, 0);
}

ZTEST(ui_input, test_encoder_null_state_is_stateless)
{
	struct remappr_ui_detents out;

	/* A NULL accumulator behaves as divisor==1 and still writes out. */
	uint32_t ret = remappr_ui_encoder_feed(NULL, -7, 4, &out);

	zassert_equal(ret, 7U);
	zassert_equal(out.steps, 7U);
	zassert_equal(out.dir, REMAPPR_UI_CCW);
}

ZTEST(ui_input, test_encoder_null_out)
{
	struct remappr_ui_encoder enc = {0};

	uint32_t ret = remappr_ui_encoder_feed(&enc, 4, 1, NULL);

	zassert_equal(ret, 4U);
}

/* ==========================================================================
 * ENCODER EXPAND
 * ========================================================================== */

ZTEST(ui_input, test_expand_cw_pairs)
{
	struct remappr_ui_raw buf[16] = {0};

	uint32_t ret = remappr_ui_encoder_expand(REMAPPR_UI_CW, 3, 0x0F00, 0x0F01,
						 buf, ARRAY_SIZE(buf) / 2);

	zassert_equal(ret, 3U);
	for (int i = 0; i < 3; i++) {
		zassert_equal(buf[2 * i].type, REMAPPR_UI_EV_KEY);
		zassert_equal(buf[2 * i].code, 0x0F00);
		zassert_equal(buf[2 * i].value, 1);     /* press  */
		zassert_equal(buf[2 * i + 1].code, 0x0F00);
		zassert_equal(buf[2 * i + 1].value, 0); /* release */
	}
}

ZTEST(ui_input, test_expand_ccw_uses_ccw_code)
{
	struct remappr_ui_raw buf[8] = {0};

	uint32_t ret = remappr_ui_encoder_expand(REMAPPR_UI_CCW, 2, 0x0F00,
						 0x0F01, buf, ARRAY_SIZE(buf) / 2);

	zassert_equal(ret, 2U);
	zassert_equal(buf[0].code, 0x0F01);
	zassert_equal(buf[2].code, 0x0F01);
}

ZTEST(ui_input, test_expand_under_write_reports_required)
{
	struct remappr_ui_raw buf[4] = {0};

	/* steps=5 but cap=2 pairs: writes 4 events, returns the REQUIRED 5 so
	 * the caller drops the remainder (no silent loss). */
	uint32_t ret = remappr_ui_encoder_expand(REMAPPR_UI_CW, 5, 0x0F00,
						 0x0F01, buf, 2);

	zassert_equal(ret, 5U);
	zassert_equal(buf[0].value, 1);
	zassert_equal(buf[3].value, 0);
}

ZTEST(ui_input, test_expand_zero_and_null)
{
	struct remappr_ui_raw buf[2] = {0};

	zassert_equal(remappr_ui_encoder_expand(REMAPPR_UI_CW, 0, 1, 2, buf, 1),
		      0U);
	/* NULL buffer with cap 0 is legal and just returns the count. */
	zassert_equal(remappr_ui_encoder_expand(REMAPPR_UI_CW, 4, 1, 2, NULL, 0),
		      4U);
}

/* ==========================================================================
 * 2. SLIDER
 * ========================================================================== */

ZTEST(ui_input, test_slider_first_always_publishes)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0;

	remappr_ui_slider_reset(&sl);
	/* Even a tiny first reading publishes (the -1 sentinel). */
	zassert_true(remappr_ui_slider_update(&sl, 1, 8, 4, &out));
	zassert_equal(out, 1);
}

ZTEST(ui_input, test_slider_multiply_first_scale)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0;

	remappr_ui_slider_reset(&sl);
	/* 2048 * 255 / 4095 == 127 (integer truncation, multiply first). */
	zassert_true(remappr_ui_slider_update(&sl, 2048, 12, 4, &out));
	zassert_equal(out, 127);
}

ZTEST(ui_input, test_slider_full_scale_and_zero)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0;

	remappr_ui_slider_reset(&sl);
	zassert_true(remappr_ui_slider_update(&sl, 4095, 12, 4, &out));
	zassert_equal(out, 255);

	remappr_ui_slider_reset(&sl);
	zassert_true(remappr_ui_slider_update(&sl, 0, 12, 4, &out));
	zassert_equal(out, 0);
}

ZTEST(ui_input, test_slider_resolution_zero_uses_fallback)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0;

	remappr_ui_slider_reset(&sl);
	/* resolution_bits<=0 -> 4095 fallback denominator. */
	zassert_true(remappr_ui_slider_update(&sl, 2048, 0, 4, &out));
	zassert_equal(out, 127);
}

ZTEST(ui_input, test_slider_deadband_suppresses_and_keeps_published)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0;

	/* bits=8 -> denom 255 -> val == raw for raw<=255 (clean fixture). */
	remappr_ui_slider_reset(&sl);
	zassert_true(remappr_ui_slider_update(&sl, 100, 8, 4, &out));
	zassert_equal(out, 100);

	/* Within deadband of the PUBLISHED 100 -> suppressed, out untouched. */
	out = 0xAA;
	zassert_false(remappr_ui_slider_update(&sl, 102, 8, 4, &out));
	zassert_equal(out, 0xAA);
	zassert_false(remappr_ui_slider_update(&sl, 103, 8, 4, &out));

	/* delta from the PUBLISHED 100 finally reaches 4 -> publishes 104,
	 * proving last_val never crept during suppression. */
	zassert_true(remappr_ui_slider_update(&sl, 104, 8, 4, &out));
	zassert_equal(out, 104);
}

ZTEST(ui_input, test_slider_deadband_zero_publishes_each)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0;

	remappr_ui_slider_reset(&sl);
	zassert_true(remappr_ui_slider_update(&sl, 50, 8, 0, &out));
	zassert_true(remappr_ui_slider_update(&sl, 50, 8, 0, &out)); /* delta 0 */
	zassert_true(remappr_ui_slider_update(&sl, 51, 8, 0, &out));
}

ZTEST(ui_input, test_slider_null_state_and_null_out)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0;

	zassert_false(remappr_ui_slider_update(NULL, 100, 8, 4, &out));

	/* A publish with a NULL out_val still returns true and updates last_val
	 * (proven by the next in-deadband sample being suppressed). */
	remappr_ui_slider_reset(&sl);
	zassert_true(remappr_ui_slider_update(&sl, 100, 8, 4, NULL));
	zassert_false(remappr_ui_slider_update(&sl, 101, 8, 4, &out));
}

ZTEST(ui_input, test_slider_scale_travel_clamp_invert)
{
	struct remappr_ui_slider_map m = {.lo = 1000, .hi = 3000};

	zassert_equal(remappr_ui_slider_scale(1000, &m), 0);
	zassert_equal(remappr_ui_slider_scale(500, &m), 0);    /* below the travel */
	zassert_equal(remappr_ui_slider_scale(2000, &m), 127); /* 1000 * 255 / 2000 */
	zassert_equal(remappr_ui_slider_scale(3000, &m), 255);
	zassert_equal(remappr_ui_slider_scale(4095, &m), 255); /* past the top */

	m.invert = true;
	zassert_equal(remappr_ui_slider_scale(1000, &m), 255);
	zassert_equal(remappr_ui_slider_scale(3000, &m), 0);

	/* Ends that are not lo < hi, or no travel at all, read 0. */
	m = (struct remappr_ui_slider_map){.lo = 3000, .hi = 3000};
	zassert_equal(remappr_ui_slider_scale(3000, &m), 0);
	zassert_equal(remappr_ui_slider_scale(3000, NULL), 0);
}

ZTEST(ui_input, test_slider_gate_matches_update)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0;

	remappr_ui_slider_reset(&sl);
	zassert_true(remappr_ui_slider_gate(&sl, 100, 4, &out));
	zassert_equal(out, 100);
	zassert_false(remappr_ui_slider_gate(&sl, 103, 4, &out)); /* inside the deadband */
	zassert_true(remappr_ui_slider_gate(&sl, 96, 4, &out));
	zassert_equal(out, 96);
	zassert_false(remappr_ui_slider_gate(NULL, 1, 4, &out));
}

/* A slow slide closes on an end in steps under the deadband: the end still
 * publishes once, and noise next to it does not flicker. */
ZTEST(ui_input, test_slider_gate_ends_always_publish)
{
	struct remappr_ui_slider sl;
	uint8_t out = 0xAA;

	remappr_ui_slider_reset(&sl);
	zassert_true(remappr_ui_slider_gate(&sl, 3, 4, &out));
	zassert_true(remappr_ui_slider_gate(&sl, 0, 4, &out)); /* 3 short of the end */
	zassert_equal(out, 0);
	zassert_false(remappr_ui_slider_gate(&sl, 0, 4, &out)); /* already published */
	zassert_false(remappr_ui_slider_gate(&sl, 1, 4, &out)); /* noise at the end */

	zassert_true(remappr_ui_slider_gate(&sl, 253, 4, &out));
	zassert_true(remappr_ui_slider_gate(&sl, 255, 4, &out));
	zassert_equal(out, 255);
	zassert_false(remappr_ui_slider_gate(&sl, 254, 4, &out));
}

/* A capture can drop its first reads (the slider driver drops the one whose
 * median still holds a pre-capture read). */
ZTEST(ui_input, test_slider_capture_skip_drops_first_reads)
{
	struct remappr_ui_slider_capture c;
	uint16_t lo = 0, hi = 0;

	remappr_ui_slider_capture_begin(&c);
	zassert_equal(c.skip, 0, "begin keeps every read");
	c.skip = 1;
	remappr_ui_slider_capture_feed(&c, 4095); /* where the wiper was parked */
	remappr_ui_slider_capture_feed(&c, 1023);
	remappr_ui_slider_capture_feed(&c, 3071);
	zassert_true(remappr_ui_slider_capture_finish(&c, 1, &lo, &hi));
	zassert_equal(lo, 1023);
	zassert_equal(hi, 3071, "the dropped read is not an end");
}

/* A rest's spread without ending the capture, and in 0..255 steps. */
ZTEST(ui_input, test_slider_rest_spread_and_noise)
{
	struct remappr_ui_slider_capture c;
	uint16_t spread = 0xFFFF;

	remappr_ui_slider_capture_begin(&c);
	zassert_false(remappr_ui_slider_capture_spread(&c, &spread)); /* nothing seen */
	remappr_ui_slider_capture_feed(&c, 2000);
	zassert_true(remappr_ui_slider_capture_spread(&c, &spread));
	zassert_equal(spread, 0);
	remappr_ui_slider_capture_feed(&c, 2012);
	remappr_ui_slider_capture_feed(&c, 2004);
	zassert_true(remappr_ui_slider_capture_spread(&c, &spread));
	zassert_equal(spread, 12);
	remappr_ui_slider_capture_cancel(&c);
	zassert_false(remappr_ui_slider_capture_spread(&c, &spread));

	zassert_equal(remappr_ui_slider_noise(0, 0, 4095), 0);
	zassert_equal(remappr_ui_slider_noise(12, 0, 4095), 1);  /* 0.75 rounds up */
	zassert_equal(remappr_ui_slider_noise(17, 0, 4095), 2);  /* 1.06 */
	zassert_equal(remappr_ui_slider_noise(32, 1023, 3071), 4); /* 3.98, a narrower travel */
	zassert_equal(remappr_ui_slider_noise(5000, 0, 4095), 255);
	zassert_equal(remappr_ui_slider_noise(1, 100, 100), 255, "empty travel");
}

ZTEST(ui_input, test_slider_capture_sweep)
{
	struct remappr_ui_slider_capture c;
	uint16_t lo = 0;
	uint16_t hi = 0;

	remappr_ui_slider_capture_begin(&c);
	zassert_false(remappr_ui_slider_capture_finish(&c, 100, &lo, &hi)); /* nothing seen */

	remappr_ui_slider_capture_feed(&c, 2000);
	remappr_ui_slider_capture_feed(&c, 2050);
	zassert_false(remappr_ui_slider_capture_finish(&c, 100, &lo, &hi)); /* no travel */
	zassert_true(c.active, "a refused finish keeps the sweep running");

	remappr_ui_slider_capture_feed(&c, 120);
	remappr_ui_slider_capture_feed(&c, 3980);
	zassert_true(remappr_ui_slider_capture_finish(&c, 100, &lo, &hi));
	zassert_equal(lo, 120);
	zassert_equal(hi, 3980);
	zassert_false(c.active);

	/* Done: further samples and a second finish change nothing. */
	remappr_ui_slider_capture_feed(&c, 0);
	zassert_false(remappr_ui_slider_capture_finish(&c, 100, &lo, &hi));

	remappr_ui_slider_capture_begin(&c);
	remappr_ui_slider_capture_feed(&c, 10);
	remappr_ui_slider_capture_cancel(&c);
	remappr_ui_slider_capture_feed(&c, 4000);
	zassert_false(remappr_ui_slider_capture_finish(&c, 100, &lo, &hi));
}

/* ==========================================================================
 * 3. POINTER
 * ========================================================================== */

ZTEST(ui_input, test_pointer_axis)
{
	zassert_equal(remappr_ui_pointer_axis(INPUT_REL_X), REMAPPR_UI_AXIS_DX);
	zassert_equal(remappr_ui_pointer_axis(INPUT_REL_Y), REMAPPR_UI_AXIS_DY);
	zassert_equal(remappr_ui_pointer_axis(INPUT_REL_WHEEL),
		      REMAPPR_UI_AXIS_WHEEL);
	zassert_equal(remappr_ui_pointer_axis(INPUT_REL_HWHEEL),
		      REMAPPR_UI_AXIS_HWHEEL);
	zassert_equal(remappr_ui_pointer_axis(INPUT_REL_MISC),
		      REMAPPR_UI_AXIS_HWHEEL); /* REL_MISC aliases HWHEEL */
	zassert_equal(remappr_ui_pointer_axis(INPUT_KEY_A),
		      REMAPPR_UI_AXIS_NONE);
}

ZTEST(ui_input, test_pointer_button_index)
{
	zassert_equal(remappr_ui_pointer_button_index(INPUT_BTN_LEFT), 0);
	zassert_equal(remappr_ui_pointer_button_index(INPUT_BTN_RIGHT), 1);
	zassert_equal(remappr_ui_pointer_button_index(INPUT_BTN_MIDDLE), 2);
	zassert_equal(remappr_ui_pointer_button_index(INPUT_BTN_BACK), 3);
	zassert_equal(remappr_ui_pointer_button_index(INPUT_BTN_FORWARD), 4);
	zassert_equal(remappr_ui_pointer_button_index(INPUT_BTN_SIDE), 5);
	zassert_equal(remappr_ui_pointer_button_index(INPUT_BTN_EXTRA), 6);
	zassert_equal(remappr_ui_pointer_button_index(INPUT_BTN_TASK), 7);
	zassert_equal(remappr_ui_pointer_button_index(INPUT_KEY_A), -1);
}

ZTEST(ui_input, test_pointer_value_pressed)
{
	zassert_true(remappr_ui_value_pressed(1));
	zassert_true(remappr_ui_value_pressed(-1)); /* any nonzero is pressed */
	zassert_false(remappr_ui_value_pressed(0));
}

/* ==========================================================================
 * 4. KEY
 * ========================================================================== */

ZTEST(ui_input, test_key_lookup)
{
	const struct remappr_ui_keymap_entry table[] = {
		{INPUT_KEY_Q}, {INPUT_KEY_W}, {INPUT_KEY_E}, {INPUT_KEY_Q},
	};

	/* First-match returns the row index. */
	zassert_equal(remappr_ui_code_lookup(table, ARRAY_SIZE(table),
					     INPUT_KEY_W), 1);
	/* Duplicate code resolves to the FIRST occurrence. */
	zassert_equal(remappr_ui_code_lookup(table, ARRAY_SIZE(table),
					     INPUT_KEY_Q), 0);
	/* Unmapped code, NULL table, and n==0 all return -1. */
	zassert_equal(remappr_ui_code_lookup(table, ARRAY_SIZE(table),
					     INPUT_KEY_Z), -1);
	zassert_equal(remappr_ui_code_lookup(NULL, 4, INPUT_KEY_Q), -1);
	zassert_equal(remappr_ui_code_lookup(table, 0, INPUT_KEY_Q), -1);
}

/* ==========================================================================
 * KIND / wire boundary
 * ========================================================================== */

ZTEST(ui_input, test_kind_is_wire)
{
	zassert_true(remappr_ui_kind_is_wire(REMAPPR_UI_KIND_KEY));
	zassert_true(remappr_ui_kind_is_wire(REMAPPR_UI_KIND_ENCODER));
	zassert_true(remappr_ui_kind_is_wire(REMAPPR_UI_KIND_POINTER));
	zassert_false(remappr_ui_kind_is_wire(REMAPPR_UI_KIND_SLIDER));
	zassert_false(remappr_ui_kind_is_wire(REMAPPR_UI_KIND_TOUCH));
	zassert_false(remappr_ui_kind_is_wire(REMAPPR_UI_KIND_JOYSTICK));

	zassert_equal(REMAPPR_UI_KIND_WIRE_MAX, REMAPPR_UI_KIND_POINTER);
	zassert_equal(REMAPPR_UI_KIND_MAX_KNOWN, REMAPPR_UI_KIND_SLIDER);
}

/* One glitched read never reaches the output; a real move does, one read late. */
ZTEST(ui_input, test_slider_median3_drops_one_glitch)
{
	struct remappr_ui_slider_median m = {0};

	zassert_equal(remappr_ui_slider_median3(&m, 4092), 4092, "the first read comes out");
	zassert_equal(remappr_ui_slider_median3(&m, 4091), 4092);
	/* A single dip (a wiper bounce at the end stop, a calibrating read). */
	zassert_equal(remappr_ui_slider_median3(&m, 3900), 4091, "a lone dip is dropped");
	zassert_equal(remappr_ui_slider_median3(&m, 4093), 4091);
	zassert_equal(remappr_ui_slider_median3(&m, 4092), 4092);

	/* A real move shows on its second read. */
	zassert_equal(remappr_ui_slider_median3(&m, 2000), 4092, "one read late");
	zassert_equal(remappr_ui_slider_median3(&m, 2000), 2000);
	zassert_equal(remappr_ui_slider_median3(&m, 2010), 2000);
	zassert_equal(remappr_ui_slider_median3(&m, 2020), 2010);
}
