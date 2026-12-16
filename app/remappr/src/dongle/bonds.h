/*
 * Remappr dongle bond persistence: settings-backed {device_type, LTK,
 * short_id, device_id, node_role} per bonded pipe (§17 key storage at rest).
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_DONGLE_BONDS_H_
#define REMAPPR_APP_DONGLE_BONDS_H_

#include <stddef.h>
#include <stdint.h>

#include <remappr/dongle_hub.h>

/** Init settings and load stored bonds into @p out (capacity @p cap).
 *  @return the number of bonds loaded, or a negative errno. */
int remappr_dongle_bonds_load(struct remappr_hub_bond *out, size_t cap);

/** Persist a completed pairing (ACT_BOND_STORE). */
int remappr_dongle_bonds_store(const struct remappr_hub_bond *bond);

/** Delete the stored bond of @p pipe (user unbond), and its node UID. */
int remappr_dongle_bonds_delete(uint8_t pipe);

/** Persist the UID @p pipe's node told (usb-ids plan 12.6), beside its bond. */
int remappr_dongle_bonds_store_uid(uint8_t pipe, const uint8_t uid[REMAPPR_NODE_UID_LEN]);

/** Forget @p pipe's stored node UID (a new bond took the pipe). */
int remappr_dongle_bonds_delete_uid(uint8_t pipe);

#endif /* REMAPPR_APP_DONGLE_BONDS_H_ */
