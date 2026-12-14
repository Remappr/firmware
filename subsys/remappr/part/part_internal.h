/*
 * Remappr part subsystem — calls shared by its sources (part.c,
 * part_control.c, part_store.c). Private to subsys/remappr/part.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip private header: shared state struct + three internal calls

#ifndef REMAPPR_PART_INTERNAL_H_
#define REMAPPR_PART_INTERNAL_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include <remappr/part_registry.h>

/** Part @p i's state (allocated by its REMAPPR_PART_DEFINE). @p i must be a
 *  valid index. */
static inline struct remappr_part_slot *part_state(uint8_t i)
{
	return remappr_part_at(i)->state;
}

/** The channels setting @p s of @p desc has values on (1 unless PER_CHANNEL),
 *  capped at what the build keeps state for. */
uint8_t part_setting_channels(const struct remappr_part_desc *desc,
			      const struct remappr_part_setting *s);

extern struct k_mutex part_lock;

/** Settle sensor @p i if it is ready and not yet settled. Lock held.
 *  @return 0 once settled, -EAGAIN while the sensor is not ready. */
int part_settle(uint8_t i);

/** Put every gated setting of part @p i whose procedure result is gone
 *  back to its default. Lock held. */
void part_drop_ungated(uint8_t i);

#if defined(CONFIG_REMAPPR_PART_RESULTS) && defined(CONFIG_SETTINGS)
/** Restore every stored procedure result (at start). */
void part_store_load(void);

/** Store procedure @p proc's result of part @p i on channel @p ch, or forget
 *  it. Lock held. */
void part_store_save(uint8_t i, uint8_t ch, uint8_t proc);
void part_store_forget(uint8_t i, uint8_t ch, uint8_t proc);
#else
/* No part keeps a result across restarts (no result-bearing part, or no
 * settings store): nothing is loaded or stored, and no store is linked. */
static inline void part_store_load(void)
{
}

static inline void part_store_save(uint8_t i, uint8_t ch, uint8_t proc)
{
	ARG_UNUSED(i);
	ARG_UNUSED(ch);
	ARG_UNUSED(proc);
}

static inline void part_store_forget(uint8_t i, uint8_t ch, uint8_t proc)
{
	ARG_UNUSED(i);
	ARG_UNUSED(ch);
	ARG_UNUSED(proc);
}
#endif

#endif /* REMAPPR_PART_INTERNAL_H_ */
