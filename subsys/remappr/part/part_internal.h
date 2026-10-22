/*
 * Remappr part subsystem — state shared by its sources (part.c,
 * part_control.c, part_store.c). Private to subsys/remappr/part.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// pattern-check: skip private header: shared state struct + three internal calls

#ifndef REMAPPR_PART_INTERNAL_H_
#define REMAPPR_PART_INTERNAL_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include <remappr/part_registry.h>

/** Per-part state. Every field is under part_lock. */
struct part_state {
	/* Each setting's default, by descriptor position: the hardware's value
	 * at settle with the board's remappr,setting-defaults over it. */
	int32_t dflt[CONFIG_REMAPPR_PART_SETTINGS_MAX];
	uint32_t known;       /* positions whose dflt was captured           */
	uint32_t early;       /* positions the personality set before settle */
	uint32_t live;        /* positions holding a live SET_SETTING value */
	uint8_t store_due;    /* procedure positions to store once DONE      */
	bool settled;
};

extern struct part_state part_states[CONFIG_REMAPPR_PART_MAX];
extern struct k_mutex part_lock;

/** Settle sensor @p i if it is ready and not yet settled. Lock held.
 *  @return 0 once settled, -EAGAIN while the sensor is not ready. */
int part_settle(uint8_t i);

/** Put every gated setting of sensor @p i whose procedure result is gone
 *  back to its default. Lock held. */
void part_drop_ungated(uint8_t i);

/** Restore every stored procedure result (at start). */
void part_store_load(void);

/** Store procedure @p proc's result of sensor @p i, or forget it. Lock held. */
void part_store_save(uint8_t i, uint8_t proc);
void part_store_forget(uint8_t i, uint8_t proc);

#endif /* REMAPPR_PART_INTERNAL_H_ */
