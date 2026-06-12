/*
 * Keyboard TX policy (§15): k repeats per state change + idle keepalive.
 * Pure logic, injected time. Owns only WHEN to send — the packet's seq byte
 * is the §17 session counter, stamped at seal time.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/radio_proto.h>

static const struct remappr_kbd_tx_config kbd_tx_default = {
	.repeats = REMAPPR_RADIO_KBD_REPEATS_DEFAULT,
	.keepalive_us = REMAPPR_RADIO_KEEPALIVE_US_DEFAULT,
};

void remappr_kbd_tx_init(struct remappr_kbd_tx *t,
			 const struct remappr_kbd_tx_config *cfg)
{
	t->cfg = (cfg != NULL) ? cfg : &kbd_tx_default;
	t->pending = 0U;
	t->last_tx_us = 0U;
	t->ever_sent = false;
}

void remappr_kbd_tx_change(struct remappr_kbd_tx *t)
{
	t->pending = (t->cfg->repeats > 0U) ? t->cfg->repeats : 1U;
}

bool remappr_kbd_tx_due(const struct remappr_kbd_tx *t, uint32_t now_us)
{
	if (t->pending > 0U) {
		return true;
	}
	if (!t->ever_sent) {
		/* Nothing to keep alive before the first state frame. */
		return false;
	}
	return (uint32_t)(now_us - t->last_tx_us) >= t->cfg->keepalive_us;
}

void remappr_kbd_tx_sent(struct remappr_kbd_tx *t, uint32_t now_us)
{
	if (t->pending > 0U) {
		t->pending--;
	}
	t->last_tx_us = now_us;
	t->ever_sent = true;
}
