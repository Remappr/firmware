/*
 * Dongle HID failsafe (§15): a device silent for ~100 ms gets an all-keys-up
 * report — a dead radio link must never leave a stuck key on screen.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_proto.h>

#include <string.h>

void remappr_failsafe_init(struct remappr_failsafe *f, uint32_t timeout_us,
			   uint32_t roster_live_us)
{
	memset(f, 0, sizeof(*f));
	remappr_failsafe_set_timeouts(f, timeout_us, roster_live_us);
}

void remappr_failsafe_set_timeouts(struct remappr_failsafe *f,
				   uint32_t timeout_us, uint32_t roster_live_us)
{
	f->timeout_us = (timeout_us != 0U) ? timeout_us
					   : REMAPPR_RADIO_FAILSAFE_US_DEFAULT;
	f->roster_live_us = (roster_live_us != 0U)
				    ? roster_live_us
				    : REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT;
}

void remappr_failsafe_rx(struct remappr_failsafe *f, uint8_t pipe,
			 uint32_t now_us)
{
	if (pipe < REMAPPR_RADIO_PIPE_FIRST || pipe > REMAPPR_RADIO_PIPE_LAST) {
		return;
	}
	f->last_rx_us[pipe] = now_us;
	f->alive |= (uint8_t)(1U << pipe);
	f->roster |= (uint8_t)(1U << pipe);
}

void remappr_failsafe_clear(struct remappr_failsafe *f, uint8_t pipe)
{
	if (pipe < REMAPPR_RADIO_PIPE_FIRST || pipe > REMAPPR_RADIO_PIPE_LAST) {
		return;
	}
	f->alive &= (uint8_t)~(1U << pipe);
	f->roster &= (uint8_t)~(1U << pipe);
}

uint8_t remappr_failsafe_tick(struct remappr_failsafe *f, uint32_t now_us)
{
	uint8_t expired = 0U;

	for (uint8_t pipe = REMAPPR_RADIO_PIPE_FIRST;
	     pipe <= REMAPPR_RADIO_PIPE_LAST; pipe++) {
		uint8_t bit = (uint8_t)(1U << pipe);

		/* Roster view lapses on its own (longer) horizon, independent
		 * of the HID bit below — an all-keys-up flap must not read as
		 * a disconnect in the §5.9 node directory. */
		if ((f->roster & bit) != 0U &&
		    (uint32_t)(now_us - f->last_rx_us[pipe]) >=
			    f->roster_live_us) {
			f->roster &= (uint8_t)~bit;
		}

		if ((f->alive & bit) == 0U) {
			continue;
		}
		if ((uint32_t)(now_us - f->last_rx_us[pipe]) >= f->timeout_us) {
			/* Fires once per silence; new traffic re-arms. */
			f->alive &= (uint8_t)~bit;
			expired |= bit;
		}
	}
	return expired;
}
