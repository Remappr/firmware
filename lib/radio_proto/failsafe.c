/*
 * Dongle HID failsafe (§15): a device silent for ~100 ms gets an all-keys-up
 * report — a dead radio link must never leave a stuck key on screen.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/radio_proto.h>

#include <string.h>

void remappr_failsafe_init(struct remappr_failsafe *f, uint32_t timeout_us)
{
	memset(f, 0, sizeof(*f));
	f->timeout_us = (timeout_us != 0U) ? timeout_us
					   : REMAPPR_RADIO_FAILSAFE_US_DEFAULT;
}

void remappr_failsafe_rx(struct remappr_failsafe *f, uint8_t pipe,
			 uint32_t now_us)
{
	if (pipe < REMAPPR_RADIO_PIPE_FIRST || pipe > REMAPPR_RADIO_PIPE_LAST) {
		return;
	}
	f->last_rx_us[pipe] = now_us;
	f->alive |= (uint8_t)(1U << pipe);
}

void remappr_failsafe_clear(struct remappr_failsafe *f, uint8_t pipe)
{
	if (pipe < REMAPPR_RADIO_PIPE_FIRST || pipe > REMAPPR_RADIO_PIPE_LAST) {
		return;
	}
	f->alive &= (uint8_t)~(1U << pipe);
}

uint8_t remappr_failsafe_tick(struct remappr_failsafe *f, uint32_t now_us)
{
	uint8_t expired = 0U;

	for (uint8_t pipe = REMAPPR_RADIO_PIPE_FIRST;
	     pipe <= REMAPPR_RADIO_PIPE_LAST; pipe++) {
		uint8_t bit = (uint8_t)(1U << pipe);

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
