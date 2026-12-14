/*
 * TDMA tick-grid math (§15). Pure functions over the injected grid config.
 * The slot search is NOT wrap-safe across the u32 epoch rollover — see the
 * clock contract on remappr_tdma_next_slot() in radio_proto.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_proto.h>

const struct remappr_tdma_config remappr_tdma_default = {
	.tick_us = 125U,
	.ticks = 32U,
	.kbd_every = 8U,
	.kbd_phase = 6U,
};

int remappr_tdma_validate(const struct remappr_tdma_config *cfg)
{
	if (cfg == NULL || cfg->tick_us == 0U || cfg->ticks < 4U ||
	    cfg->kbd_every == 0U || cfg->kbd_every > cfg->ticks ||
	    cfg->kbd_phase >= cfg->kbd_every) {
		return REMAPPR_RP_EINVAL;
	}
	/* The keyboard cadence must collide with neither the beacon (tick 0)
	 * nor the contention slot (last tick). */
	if (cfg->kbd_phase == 0U ||
	    ((cfg->ticks - 1U) % cfg->kbd_every) == cfg->kbd_phase) {
		return REMAPPR_RP_EINVAL;
	}
	return REMAPPR_RP_OK;
}

uint32_t remappr_tdma_period_us(const struct remappr_tdma_config *cfg)
{
	return cfg->tick_us * (uint32_t)cfg->ticks;
}

enum remappr_tdma_owner remappr_tdma_owner_of(const struct remappr_tdma_config *cfg,
					      uint8_t tick)
{
	if (tick == 0U) {
		return REMAPPR_TDMA_BEACON;
	}
	if (tick == cfg->ticks - 1U) {
		return REMAPPR_TDMA_CONTENTION;
	}
	if ((tick % cfg->kbd_every) == cfg->kbd_phase) {
		return REMAPPR_TDMA_KEYBOARD;
	}
	return REMAPPR_TDMA_MOUSE;
}

int remappr_tdma_next_slot(const struct remappr_tdma_config *cfg,
			   enum remappr_tdma_owner owner,
			   uint32_t now_us, uint32_t *slot_us)
{
	if (remappr_tdma_validate(cfg) != REMAPPR_RP_OK || slot_us == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	return remappr_tdma_next_slot_prevalidated(cfg, owner, now_us, slot_us);
}

int remappr_tdma_next_slot_prevalidated(const struct remappr_tdma_config *cfg,
					enum remappr_tdma_owner owner,
					uint32_t now_us, uint32_t *slot_us)
{
	/* Work in ticks since epoch zero and scan forward tick by tick (at most
	 * one full period, <= 255 iterations). Not wrap-safe: 2^32 µs is not a
	 * period multiple, so the grid phase jumps at rollover — callers only ask
	 * about slots a few periods past a fresh beacon anchor (header contract). */
	uint32_t tick_no = now_us / cfg->tick_us;

	if ((now_us % cfg->tick_us) != 0U) {
		tick_no++; /* a slot must START at or after now */
	}

	for (uint32_t i = 0; i <= cfg->ticks; i++) {
		uint32_t t = tick_no + i;
		uint8_t in_period = (uint8_t)(t % cfg->ticks);

		if (remappr_tdma_owner_of(cfg, in_period) == owner) {
			*slot_us = t * cfg->tick_us;
			return REMAPPR_RP_OK;
		}
	}
	return REMAPPR_RP_EINVAL; /* unreachable for a valid grid */
}
