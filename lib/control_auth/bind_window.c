/*
 * Remappr control-plane rebind window — pure timing FSM (architecture plan §19).
 *
 * A device that already holds a control bond must not let an untrusted host
 * silently replace it. A rebind (FINISH against expected_bond=NULL, then a fresh
 * bond_store) is therefore accepted only while a physical-presence window is
 * open. This is the Zephyr-free timing core: open-with-deadline, expire-by-clock,
 * close. The device glue (subsys/remappr/control_auth) drives it from k_uptime
 * and the §G safe-boot button; a factory-fresh device needs no window (it has no
 * bond to protect). Injected-clock so it is unit-tested on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_auth.h>

void remappr_control_bind_window_open(struct remappr_control_bind_window *w,
				      uint64_t now_ms, uint32_t duration_ms)
{
	if (w == NULL) {
		return;
	}
	w->open = true;
	w->deadline_ms = now_ms + (uint64_t)duration_ms;
}

bool remappr_control_bind_window_is_open(
	const struct remappr_control_bind_window *w, uint64_t now_ms)
{
	return w != NULL && w->open && now_ms < w->deadline_ms;
}

void remappr_control_bind_window_close(struct remappr_control_bind_window *w)
{
	if (w != NULL) {
		w->open = false;
	}
}
