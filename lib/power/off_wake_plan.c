/*
 * Which inputs wake the device from power off (remappr/off_wake.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/off_wake.h>

#define LINES_MAX 32U

/* The pin that holds each line, as pin_key + 1 (0 = free). */
struct line_table {
	uint32_t holder[LINES_MAX];
};

static bool line_claim(struct line_table *t, const struct remappr_off_pin *p)
{
	if (p->line >= LINES_MAX) {
		return false;
	}
	const uint32_t me = (uint32_t)p->pin_key + 1U;

	if (t->holder[p->line] == 0U) {
		t->holder[p->line] = me;
	}
	return t->holder[p->line] == me;
}

static bool pin_wakes(struct line_table *t, const struct remappr_off_pin *p)
{
	if (p->kind == REMAPPR_OFF_PIN_ANY) {
		return true;
	}
	return p->kind == REMAPPR_OFF_PIN_LINE && line_claim(t, p);
}

static bool input_wakes(struct line_table *t, const struct remappr_off_input *in,
			const struct remappr_off_pin *pins, size_t n_pins,
			const struct remappr_off_policy *policy)
{
	if (in->dead || in->count == 0U || (size_t)in->first + in->count > n_pins) {
		return false;
	}
	if (in->needs_hold && !policy->can_hold) {
		return false;
	}
	/* Claim on a copy: an input that cannot wake takes no line from the
	 * inputs after it. */
	struct line_table trial = *t;

	for (uint8_t i = 0; i < in->count; i++) {
		if (!pin_wakes(&trial, &pins[in->first + i])) {
			return false;
		}
	}
	*t = trial;
	return true;
}

bool remappr_off_wake_plan(const struct remappr_off_input *in, size_t n_in,
			   const struct remappr_off_pin *pins, size_t n_pins,
			   const struct remappr_off_policy *policy, bool *ok)
{
	struct line_table t = {0};
	size_t waking = 0U;

	/* The board's picks take their lines first. */
	for (size_t i = 0; i < n_pins; i++) {
		if (pins[i].preferred && pins[i].kind == REMAPPR_OFF_PIN_LINE) {
			(void)line_claim(&t, &pins[i]);
		}
	}
	for (size_t i = 0; i < n_in; i++) {
		ok[i] = input_wakes(&t, &in[i], pins, n_pins, policy);
		waking += ok[i] ? 1U : 0U;
	}
	if (waking == 0U) {
		return false;
	}
	return policy->partial || waking == n_in;
}
