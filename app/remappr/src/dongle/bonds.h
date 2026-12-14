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

/** Delete the stored bond of @p pipe (user unbond). */
int remappr_dongle_bonds_delete(uint8_t pipe);

#endif /* REMAPPR_APP_DONGLE_BONDS_H_ */
