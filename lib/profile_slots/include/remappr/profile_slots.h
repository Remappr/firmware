/*
 * Remappr BLE multi-host profile slots (architecture plan §13, M6). Pure C, no
 * Zephyr Bluetooth dependency — the fuzzable decision core that the BLE host
 * glue (subsys/remappr/ble) drives. One manager owns N slots; each slot is a
 * distinct BLE host identity (a paired/bonded peer). Exactly one slot is
 * "active": the one we advertise as and connect through.
 *
 * Like the join/election FSMs (node_proto.h, node_election.h), this is pure:
 * an operation (select/clear) or a BLE host event (connected/disconnected/
 * bonded) goes in, and an action bitmask comes out describing what the host
 * stack must do (stop advertising, disconnect, advertise directed/pairable,
 * delete the bond). The glue performs the actions against the active slot's
 * identity; the manager never calls Zephyr. So it is unit-tested and fuzzed on
 * native_sim before any radio exists.
 *
 * Semantics mirror the common keyboard "BT profile" UX: keys/commands switch
 * the active slot; a slot with a bond reconnects (directed advertising), an
 * empty slot opens pairing (connectable + pairable advertising). Clearing a
 * slot deletes its bond.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PROFILE_SLOTS_H_
#define REMAPPR_PROFILE_SLOTS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Hard ceiling on slot count (sizes the fixed slot array). The active count is
 *  chosen at init (Kconfig-driven in the glue) and must not exceed this. */
#define REMAPPR_PSLOT_MAX 8u

/** Sentinel "no slot". */
#define REMAPPR_PSLOT_NONE 0xFFu

/**
 * Actions the BLE host glue must perform after an operation/event, against the
 * manager's active slot identity (read via remappr_profile_active()). A bitmask
 * — several may be set, and the glue applies them in a natural order:
 * stop/disconnect the old link first, then start the new advertising.
 */
enum remappr_pslot_action {
	REMAPPR_PSLOT_ACT_NONE         = 0,
	REMAPPR_PSLOT_ACT_STOP_ADV     = 1u << 0, /**< stop any current advertising */
	REMAPPR_PSLOT_ACT_DISCONNECT   = 1u << 1, /**< drop the active slot's link */
	REMAPPR_PSLOT_ACT_ADV_DIRECTED = 1u << 2, /**< advertise to the bonded peer (reconnect) */
	REMAPPR_PSLOT_ACT_ADV_PAIRABLE = 1u << 3, /**< connectable + pairable advertising (open pairing) */
	REMAPPR_PSLOT_ACT_UNBOND       = 1u << 4, /**< delete the target slot's bond */
};

/** Per-slot state. A slot may be bonded (a stored pairing) and/or connected. */
struct remappr_pslot {
	bool bonded;     /**< a bond/identity exists for this slot */
	bool connected;  /**< a peer is currently linked on this slot */
};

/** The profile-slot manager. Treat as opaque; use the API below. */
struct remappr_profile_mgr {
	struct remappr_pslot slots[REMAPPR_PSLOT_MAX];
	uint8_t count;   /**< number of usable slots [1, REMAPPR_PSLOT_MAX] */
	uint8_t active;  /**< index of the active slot [0, count) */
};

/**
 * Initialize @p m with @p count slots (clamped to [1, REMAPPR_PSLOT_MAX]); all
 * slots start empty and slot 0 is active. Returns the clamped count.
 */
uint8_t remappr_profile_init(struct remappr_profile_mgr *m, uint8_t count);

/** The active slot index, or REMAPPR_PSLOT_NONE if @p m is NULL. */
uint8_t remappr_profile_active(const struct remappr_profile_mgr *m);

/** Read-only view of a slot's state, or NULL if @p idx is out of range. */
const struct remappr_pslot *remappr_profile_slot(const struct remappr_profile_mgr *m,
						 uint8_t idx);

/**
 * Action to bring advertising up for the active slot once the BLE host is
 * ready: ADV_DIRECTED if the active slot is bonded, else ADV_PAIRABLE. Does not
 * change state. Returns ACT_NONE if @p m is NULL.
 */
uint32_t remappr_profile_start(const struct remappr_profile_mgr *m);

/**
 * Switch the active slot to @p idx. If @p idx is already active or out of
 * range, returns ACT_NONE. Otherwise tears down the old slot (STOP_ADV, plus
 * DISCONNECT if it was connected), makes @p idx active, and brings it up
 * (ADV_DIRECTED if bonded, else ADV_PAIRABLE).
 */
uint32_t remappr_profile_select(struct remappr_profile_mgr *m, uint8_t idx);

/** Select the next/previous slot, wrapping. Convenience over _select. */
uint32_t remappr_profile_next(struct remappr_profile_mgr *m);
uint32_t remappr_profile_prev(struct remappr_profile_mgr *m);

/**
 * Clear (unbond) slot @p idx. Always emits UNBOND for @p idx and marks it
 * empty. If @p idx is the active slot, also tears down its link (DISCONNECT if
 * connected) and reopens pairing on it (ADV_PAIRABLE). Out-of-range → ACT_NONE.
 */
uint32_t remappr_profile_clear(struct remappr_profile_mgr *m, uint8_t idx);

/* ---- BLE host events fed back into the manager --------------------------- */

/** A peer connected on slot @p idx. Marks it connected. */
uint32_t remappr_profile_on_connected(struct remappr_profile_mgr *m, uint8_t idx);

/**
 * The peer on slot @p idx disconnected. Marks it not-connected; if @p idx is
 * the active slot, re-advertises (ADV_DIRECTED if still bonded, else
 * ADV_PAIRABLE) so the link auto-recovers.
 */
uint32_t remappr_profile_on_disconnected(struct remappr_profile_mgr *m, uint8_t idx);

/** Pairing/bonding completed on slot @p idx. Marks it bonded. */
uint32_t remappr_profile_on_bonded(struct remappr_profile_mgr *m, uint8_t idx);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PROFILE_SLOTS_H_ */
