/*
 * Remappr shared UI/sensor input normalization — pure implementation.
 *
 * Byte-faithful lift of the input-normalizing logic previously open-coded in
 * app/keyboard_node/src/main.c (encoder rel->detent, ADC slider) and
 * app/mouse/src/main.c (pointer REL/BTN). See lib/ui/include/remappr/ui_input.h for
 * the contract and the frozen-wire rationale.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/ui_input.h>

/* Only the .c depends on node_proto, purely to pin the host-kind enum to the
 * FROZEN wire nibble at compile time (mirror idiom, cf. role_mgr.c). The header
 * stays node_proto-free so the pure vocabulary never drags the wire codec in. */
#include <remappr/node_proto.h>

_Static_assert((int)REMAPPR_UI_KIND_KEY == (int)REMAPPR_INPUT_KEY,
	       "REMAPPR_UI_KIND_KEY must mirror the frozen wire nibble");
_Static_assert((int)REMAPPR_UI_KIND_ENCODER == (int)REMAPPR_INPUT_ENCODER,
	       "REMAPPR_UI_KIND_ENCODER must mirror the frozen wire nibble");
_Static_assert((int)REMAPPR_UI_KIND_POINTER == (int)REMAPPR_INPUT_POINTER,
	       "REMAPPR_UI_KIND_POINTER must mirror the frozen wire nibble");

#ifndef REMAPPR_UI_INPUT_NO_INPUT_CODES
/* Pin the neutral raw tags to Zephyr's INPUT_EV_* so the glue can assign
 * evt->type straight across without a translation table. */
_Static_assert((int)REMAPPR_UI_EV_KEY == INPUT_EV_KEY, "EV_KEY tag drift");
_Static_assert((int)REMAPPR_UI_EV_REL == INPUT_EV_REL, "EV_REL tag drift");
_Static_assert((int)REMAPPR_UI_EV_ABS == INPUT_EV_ABS, "EV_ABS tag drift");
#endif

/* ==========================================================================
 * 1. ENCODER
 * ========================================================================== */

void remappr_ui_encoder_reset(struct remappr_ui_encoder *enc)
{
	if (enc == NULL) {
		return;
	}
	enc->residual = 0;
}

uint32_t remappr_ui_encoder_feed(struct remappr_ui_encoder *enc, int32_t rel,
				 int32_t counts_per_detent,
				 struct remappr_ui_detents *out)
{
	const int32_t divisor = (counts_per_detent <= 0) ? 1 : counts_per_detent;
	const enum remappr_ui_rotation dir =
		(rel >= 0) ? REMAPPR_UI_CW : REMAPPR_UI_CCW;
	uint32_t steps;

	if (divisor == 1 || enc == NULL) {
		/* One detent per count — today's exact behavior. Compute the
		 * magnitude of @p rel without ever evaluating abs(INT32_MIN) or
		 * -INT32_MIN (both UB). */
		uint32_t mag;

		if (rel == INT32_MIN) {
			mag = (uint32_t)INT32_MAX + 1u; /* true |INT32_MIN| */
		} else {
			mag = (rel >= 0) ? (uint32_t)rel : (uint32_t)(-rel);
		}
		steps = mag;
	} else {
		/* counts_per_detent > 1: signed accumulation in int64 so neither
		 * the running residual nor the magnitude can overflow/UB. A
		 * direction reversal discards the opposite-sign residual first,
		 * so a wiggle banks no phantom detents. */
		int64_t residual = (int64_t)enc->residual;
		const int64_t delta = (int64_t)rel;

		if ((residual > 0 && delta < 0) || (residual < 0 && delta > 0)) {
			residual = 0;
		}
		residual += delta;

		const int64_t magnitude = (residual < 0) ? -residual : residual;
		const int64_t whole = magnitude / divisor;
		const int64_t remainder = magnitude - whole * divisor;

		steps = (uint32_t)whole;
		enc->residual = (int32_t)((residual < 0) ? -remainder : remainder);
	}

	if (out != NULL) {
		out->dir = dir;
		out->steps = steps;
	}
	return steps;
}

uint32_t remappr_ui_encoder_expand(enum remappr_ui_rotation dir, uint32_t steps,
				   uint16_t cw_code, uint16_t ccw_code,
				   struct remappr_ui_raw *out_pairs, size_t cap)
{
	const uint16_t code = (dir == REMAPPR_UI_CW) ? cw_code : ccw_code;

	if (out_pairs != NULL && cap > 0) {
		const size_t n = ((uint64_t)steps < (uint64_t)cap)
					 ? (size_t)steps
					 : cap;

		for (size_t i = 0; i < n; i++) {
			struct remappr_ui_raw press = {
				.type = REMAPPR_UI_EV_KEY,
				.code = code,
				.value = 1,
				.sync = false,
			};
			struct remappr_ui_raw release = {
				.type = REMAPPR_UI_EV_KEY,
				.code = code,
				.value = 0,
				.sync = false,
			};

			out_pairs[2 * i] = press;
			out_pairs[2 * i + 1] = release;
		}
	}

	/* Always report the REQUIRED pair count so the caller detects an
	 * under-write and drops the surplus at its queue (today's per-step
	 * msgq drop) — the lib never silently swallows detents. */
	return steps;
}

/* ==========================================================================
 * 2. SLIDER
 * ========================================================================== */

uint16_t remappr_ui_slider_median3(struct remappr_ui_slider_median *m, uint16_t raw)
{
	if (!m->primed) {
		m->s[0] = m->s[1] = m->s[2] = raw;
		m->next = 0U;
		m->primed = true;
	}
	m->s[m->next] = raw;
	m->next = (uint8_t)((m->next + 1U) % 3U);

	const uint16_t a = m->s[0], b = m->s[1], c = m->s[2];
	const uint16_t lo = (a < b) ? a : b;
	const uint16_t hi = (a < b) ? b : a;

	if (c < lo) {
		return lo;
	}
	return (c > hi) ? hi : c;
}

void remappr_ui_slider_reset(struct remappr_ui_slider *sl)
{
	if (sl == NULL) {
		return;
	}
	sl->last_val = -1;
}

bool remappr_ui_slider_update(struct remappr_ui_slider *sl, uint16_t raw,
			      int resolution_bits, int deadband,
			      uint8_t *out_val)
{
	if (sl == NULL) {
		return false;
	}

	/* Full-scale code for the channel resolution. Guard the shift against a
	 * garbage/overflowing resolution (the original assumed a sane 8..16);
	 * an unusable resolution falls back to the 12-bit denominator. */
	int max = 0;

	if (resolution_bits > 0 && resolution_bits < 31) {
		max = (1 << resolution_bits) - 1;
	}
	const int denom = (max > 0) ? max : REMAPPR_UI_SLIDER_FALLBACK_MAX;

	/* Map raw -> 0..255. MULTIPLY FIRST to preserve the exact integer
	 * truncation of the original fader_poll. */
	const int val = ((int)raw * 255) / denom;

	return remappr_ui_slider_gate(sl, (uint8_t)((val > 255) ? 255 : val), deadband, out_val);
}

bool remappr_ui_slider_gate(struct remappr_ui_slider *sl, uint8_t val, int deadband,
			    uint8_t *out_val)
{
	if (sl == NULL) {
		return false;
	}

	const int delta = ((int)val > sl->last_val) ? ((int)val - sl->last_val)
						     : (sl->last_val - (int)val);

	/* An end of the travel always publishes once it is reached: a slow
	 * slide closes on the end in steps smaller than the deadband, which
	 * would otherwise leave the output a few counts short of 0 / 255. */
	const bool new_end = (val == 0U || val == 255U) && (int)val != sl->last_val;

	/* Deadband suppresses output but does NOT update last_val (drift is
	 * measured against the last PUBLISHED value). The -1 sentinel forces
	 * the first sample to publish. */
	if (sl->last_val >= 0 && delta < deadband && !new_end) {
		return false;
	}

	sl->last_val = (int16_t)val;
	if (out_val != NULL) {
		*out_val = val;
	}
	return true;
}

uint8_t remappr_ui_slider_scale(uint16_t raw, const struct remappr_ui_slider_map *m)
{
	if (m == NULL || m->lo >= m->hi) {
		return 0U;
	}

	uint32_t at = 0U;

	if (raw >= m->hi) {
		at = (uint32_t)(m->hi - m->lo);
	} else if (raw > m->lo) {
		at = (uint32_t)(raw - m->lo);
	}

	const uint32_t val = (at * 255U) / (uint32_t)(m->hi - m->lo);

	return (uint8_t)(m->invert ? (255U - val) : val);
}

void remappr_ui_slider_capture_begin(struct remappr_ui_slider_capture *c)
{
	if (c == NULL) {
		return;
	}
	*c = (struct remappr_ui_slider_capture){.lo = UINT16_MAX, .hi = 0U, .active = true};
}

void remappr_ui_slider_capture_feed(struct remappr_ui_slider_capture *c, uint16_t raw)
{
	if (c == NULL || !c->active) {
		return;
	}
	if (c->skip > 0U) {
		c->skip--;
		return;
	}
	c->lo = (raw < c->lo) ? raw : c->lo;
	c->hi = (raw > c->hi) ? raw : c->hi;
	c->seen = true;
}

void remappr_ui_slider_capture_cancel(struct remappr_ui_slider_capture *c)
{
	if (c == NULL) {
		return;
	}
	c->active = false;
}

bool remappr_ui_slider_capture_finish(struct remappr_ui_slider_capture *c, uint16_t min_span,
				      uint16_t *lo, uint16_t *hi)
{
	const uint16_t need = (min_span > 0U) ? min_span : 1U;

	if (c == NULL || !c->active || !c->seen || c->hi < c->lo ||
	    (uint32_t)(c->hi - c->lo) < need) {
		return false;
	}
	*lo = c->lo;
	*hi = c->hi;
	c->active = false;
	return true;
}

bool remappr_ui_slider_capture_spread(const struct remappr_ui_slider_capture *c,
				      uint16_t *spread)
{
	if (c == NULL || !c->active || !c->seen || c->hi < c->lo) {
		return false;
	}
	*spread = (uint16_t)(c->hi - c->lo);
	return true;
}

uint8_t remappr_ui_slider_noise(uint16_t spread, uint16_t lo, uint16_t hi)
{
	if (lo >= hi) {
		return 255U;
	}

	const uint32_t span = (uint32_t)(hi - lo);
	const uint32_t steps = ((uint32_t)spread * 255U + span - 1U) / span;

	return (uint8_t)((steps > 255U) ? 255U : steps);
}

/* ==========================================================================
 * 3. POINTER
 * ========================================================================== */

enum remappr_ui_pointer_axis remappr_ui_pointer_axis(uint16_t rel_code)
{
#ifndef REMAPPR_UI_INPUT_NO_INPUT_CODES
	switch (rel_code) {
	case INPUT_REL_X:
		return REMAPPR_UI_AXIS_DX;
	case INPUT_REL_Y:
		return REMAPPR_UI_AXIS_DY;
	case INPUT_REL_WHEEL:
		return REMAPPR_UI_AXIS_WHEEL;
	case INPUT_REL_HWHEEL:
	case INPUT_REL_MISC:
		return REMAPPR_UI_AXIS_HWHEEL;
	default:
		return REMAPPR_UI_AXIS_NONE;
	}
#else
	(void)rel_code;
	return REMAPPR_UI_AXIS_NONE;
#endif
}

int remappr_ui_pointer_button_index(uint16_t btn_code)
{
#ifndef REMAPPR_UI_INPUT_NO_INPUT_CODES
	switch (btn_code) {
	case INPUT_BTN_LEFT:
		return 0;
	case INPUT_BTN_RIGHT:
		return 1;
	case INPUT_BTN_MIDDLE:
		return 2;
	case INPUT_BTN_BACK:
		return 3;
	case INPUT_BTN_FORWARD:
		return 4;
	case INPUT_BTN_SIDE:
		return 5;
	case INPUT_BTN_EXTRA:
		return 6;
	case INPUT_BTN_TASK:
		return 7;
	default:
		return -1;
	}
#else
	(void)btn_code;
	return -1;
#endif
}

/* ==========================================================================
 * 4. KEY
 * ========================================================================== */

int remappr_ui_code_lookup(const struct remappr_ui_keymap_entry *table,
			   size_t n, uint16_t code)
{
	if (table == NULL || n == 0) {
		return -1;
	}
	for (size_t i = 0; i < n; i++) {
		if (table[i].input_code == code) {
			return (int)i;
		}
	}
	return -1;
}
