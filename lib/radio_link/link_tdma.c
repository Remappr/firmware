/*
 * Remappr radio link — TDMA timing + channel hopping math (split out of link.c for navigability; see
 * link_internal.h). Pure logic over radio_proto + radio_crypto; all state is
 * in the caller-owned struct remappr_link. Cross-TU helpers use the rl_ prefix.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_link.h>

#include "link_internal.h"

#include <string.h>

/* ---- small helpers ----------------------------------------------------------- */

uint32_t rl_period_of(const struct remappr_link *link)
{
	return remappr_tdma_period_us(&link->cfg.tdma);
}

uint32_t rl_epoch_at(const struct remappr_link *link, uint32_t local_us)
{
	return local_us + link->epoch_offset;
}

/* True when @p epoch_now currently sits inside an @p owner tick. The service
 * thread is woken on the first kernel tick at-or-after a slot boundary, so its
 * epoch lands a few µs PAST the grid point — an exact "next_slot == epoch" test
 * (which the unit tests satisfy by feeding perfectly aligned timestamps) never
 * matches on real hardware, where now_us() floors to the ~30 µs kernel tick.
 * Accept the whole tick window instead; the jitter is far below one tick. */
bool rl_in_owner_slot(const struct remappr_link *link, uint32_t epoch_now,
			  enum remappr_tdma_owner owner)
{
	const struct remappr_tdma_config *cfg = &link->cfg.tdma;
	uint8_t tick = (uint8_t)((epoch_now / cfg->tick_us) % cfg->ticks);

	return remappr_tdma_owner_of(cfg, tick) == owner;
}

uint8_t rl_channel_for_epoch(const struct remappr_link *link,
				 uint32_t epoch_us)
{
	/* §16: the channel advances once per REMAPPR_RADIO_HOP_PERIODS-period
	 * dwell, not every period — the dongle holds each channel for the dwell
	 * (it can only re-tune cheaply when it beacons), so the device must
	 * predict the same dwell channel from the map + epoch. */
	uint32_t dwell = rl_period_of(link) * REMAPPR_RADIO_HOP_PERIODS;
	uint32_t idx = (epoch_us / dwell) % link->map_count;

	return link->map[idx];
}

/*
 * Beacon-window math (§16): the beacon-period boundaries are the beacon
 * instants — which need not coincide with the epoch grid's tick 0 (the dongle
 * glue seeds its epoch independently of its beacon timer). Anchor every window
 * calculation at the last beacon's own epoch stamp, never at epoch zero. (The
 * channel itself then advances once per REMAPPR_RADIO_HOP_PERIODS-period dwell,
 * rl_channel_for_epoch() above.)
 */
uint32_t rl_cur_window_epoch(const struct remappr_link *link,
				 uint32_t epoch_now)
{
	uint32_t since = epoch_now - link->beacon_epoch;

	return link->beacon_epoch + (since / rl_period_of(link)) * rl_period_of(link);
}

uint8_t rl_window_channel(const struct remappr_link *link,
			      uint32_t epoch_now)
{
	return rl_channel_for_epoch(link, rl_cur_window_epoch(link, epoch_now));
}

/* Pointer-class devices stream state at hundreds of reports a second, so a
 * mouse and a joystick (input-layout plan §7) take the dense slots; every
 * other type takes the keyboard cadence. */
enum remappr_tdma_owner rl_input_owner(const struct remappr_link *link)
{
	switch (link->cfg.device_type) {
	case REMAPPR_RADIO_DEV_MOUSE:
	case REMAPPR_RADIO_DEV_JOYSTICK:
		return REMAPPR_TDMA_MOUSE;
	default:
		return REMAPPR_TDMA_KEYBOARD;
	}
}

