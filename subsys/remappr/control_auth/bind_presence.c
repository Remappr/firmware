/*
 * Remappr control-plane rebind presence glue (architecture plan §19).
 *
 * The device's single shared rebind window: a presence-gated interval during
 * which a bonded device will accept a new host identity (replacing the old
 * bond). Opened by a deliberate physical-presence gesture the app passes in
 * (the §G safe-boot button held at boot), it spans CONFIG_REMAPPR_CONTROL_BIND_
 * WINDOW_MS of uptime and is consumed by the first completed rebind, mirroring
 * the dongle's one-pairing-per-button-press window (§17). The timing logic is
 * the pure FSM in lib/control_auth (bind_window.c); this only binds it to a
 * monotonic clock and a process-wide instance shared by every transport.
 *
 * Presence is injected (not read here) so this layer needs no safe-mode
 * dependency and a board may use any presence source.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_auth.h>

#include <zephyr/kernel.h>

static struct remappr_control_bind_window bind_window;

void remappr_control_bind_bootstrap(bool presence)
{
	if (presence) {
		remappr_control_bind_window_open(
			&bind_window, (uint64_t)k_uptime_get(),
			CONFIG_REMAPPR_CONTROL_BIND_WINDOW_MS);
	}
}

bool remappr_control_bind_active(void)
{
	return remappr_control_bind_window_is_open(&bind_window,
						   (uint64_t)k_uptime_get());
}

void remappr_control_bind_consumed(void)
{
	remappr_control_bind_window_close(&bind_window);
}
