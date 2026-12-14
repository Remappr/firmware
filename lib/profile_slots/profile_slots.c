/*
 * Remappr BLE multi-host profile-slot manager (see lib/profile_slots/include/remappr/profile_slots.h,
 * §13). Pure logic, no Zephyr Bluetooth dependency — events in, action bitmask
 * out — so it runs identically under the BLE host glue and is unit-tested and
 * fuzzed on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/profile_slots.h>

/* Action to bring slot @p idx up: directed advertising to a bonded peer, else
 * connectable + pairable advertising to open pairing. */
static uint32_t bring_up(const struct remappr_profile_mgr *m, uint8_t idx)
{
	return m->slots[idx].bonded ? REMAPPR_PSLOT_ACT_ADV_DIRECTED
				    : REMAPPR_PSLOT_ACT_ADV_PAIRABLE;
}

uint8_t remappr_profile_init(struct remappr_profile_mgr *m, uint8_t count)
{
	if (m == NULL) {
		return 0;
	}
	if (count < 1u) {
		count = 1u;
	} else if (count > REMAPPR_PSLOT_MAX) {
		count = REMAPPR_PSLOT_MAX;
	}

	for (uint8_t i = 0; i < REMAPPR_PSLOT_MAX; i++) {
		m->slots[i].bonded = false;
		m->slots[i].connected = false;
	}
	m->count = count;
	m->active = 0;
	return count;
}

uint8_t remappr_profile_active(const struct remappr_profile_mgr *m)
{
	return m != NULL ? m->active : REMAPPR_PSLOT_NONE;
}

const struct remappr_pslot *remappr_profile_slot(const struct remappr_profile_mgr *m,
						 uint8_t idx)
{
	if (m == NULL || idx >= m->count) {
		return NULL;
	}
	return &m->slots[idx];
}

uint32_t remappr_profile_start(const struct remappr_profile_mgr *m)
{
	if (m == NULL) {
		return REMAPPR_PSLOT_ACT_NONE;
	}
	return bring_up(m, m->active);
}

uint32_t remappr_profile_select(struct remappr_profile_mgr *m, uint8_t idx)
{
	if (m == NULL || idx >= m->count || idx == m->active) {
		return REMAPPR_PSLOT_ACT_NONE;
	}

	/* Tear down the slot we are leaving. */
	uint32_t act = REMAPPR_PSLOT_ACT_STOP_ADV;

	if (m->slots[m->active].connected) {
		act |= REMAPPR_PSLOT_ACT_DISCONNECT;
	}

	m->active = idx;
	return act | bring_up(m, idx);
}

uint32_t remappr_profile_next(struct remappr_profile_mgr *m)
{
	if (m == NULL) {
		return REMAPPR_PSLOT_ACT_NONE;
	}
	return remappr_profile_select(m, (uint8_t)((m->active + 1u) % m->count));
}

uint32_t remappr_profile_prev(struct remappr_profile_mgr *m)
{
	if (m == NULL) {
		return REMAPPR_PSLOT_ACT_NONE;
	}
	return remappr_profile_select(m,
		(uint8_t)((m->active + m->count - 1u) % m->count));
}

uint32_t remappr_profile_clear(struct remappr_profile_mgr *m, uint8_t idx)
{
	if (m == NULL || idx >= m->count) {
		return REMAPPR_PSLOT_ACT_NONE;
	}

	uint32_t act = REMAPPR_PSLOT_ACT_UNBOND;

	/* Clearing the active slot drops its link and reopens pairing on it. */
	if (idx == m->active && m->slots[idx].connected) {
		act |= REMAPPR_PSLOT_ACT_DISCONNECT;
	}

	m->slots[idx].bonded = false;
	m->slots[idx].connected = false;

	if (idx == m->active) {
		act |= REMAPPR_PSLOT_ACT_ADV_PAIRABLE;
	}
	return act;
}

uint32_t remappr_profile_on_connected(struct remappr_profile_mgr *m, uint8_t idx)
{
	if (m == NULL || idx >= m->count) {
		return REMAPPR_PSLOT_ACT_NONE;
	}
	m->slots[idx].connected = true;
	return REMAPPR_PSLOT_ACT_NONE;
}

uint32_t remappr_profile_on_disconnected(struct remappr_profile_mgr *m, uint8_t idx)
{
	if (m == NULL || idx >= m->count) {
		return REMAPPR_PSLOT_ACT_NONE;
	}
	m->slots[idx].connected = false;

	/* Only the active slot keeps the radio; re-advertise to auto-recover. */
	if (idx == m->active) {
		return bring_up(m, idx);
	}
	return REMAPPR_PSLOT_ACT_NONE;
}

uint32_t remappr_profile_on_bonded(struct remappr_profile_mgr *m, uint8_t idx)
{
	if (m == NULL || idx >= m->count) {
		return REMAPPR_PSLOT_ACT_NONE;
	}
	m->slots[idx].bonded = true;
	return REMAPPR_PSLOT_ACT_NONE;
}
