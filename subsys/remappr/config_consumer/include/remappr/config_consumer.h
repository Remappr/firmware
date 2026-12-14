// Pattern check: Observer (Tier 1) — applied — config consumers register themselves in a link-time list; the config path notifies every one on check/apply instead of naming them.
/*
 * Remappr config consumers (display part design §3): a service that reads its
 * own table from the active config registers here, and every config path
 * (keyboard store gate + activation, device_config) asks all of them, so a new
 * table needs no edit in those paths. The keyboard's own tables are consumers
 * too. Consumers are called in no promised order: tables that build on each
 * other belong to one consumer.
 *
 *     static int my_check(const uint8_t *blob, size_t len) { ... }
 *     static void my_apply(const uint8_t *blob, size_t len) { ... }
 *     REMAPPR_CONFIG_CONSUMER_DEFINE(my_table, my_check, my_apply);
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONFIG_CONSUMER_H_
#define REMAPPR_CONFIG_CONSUMER_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/iterable_sections.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One service that reads a table of the config. */
struct remappr_config_consumer {
	/** Would @p blob's table be refused? 0, or a negative
	 *  remappr_config_result (VALIDATE_CONFIG then fails). */
	int (*check)(const uint8_t *blob, size_t len);
	/** Take @p blob's table (already checked); NULL / 0 = the defaults. */
	void (*apply)(const uint8_t *blob, size_t len);
};

#define REMAPPR_CONFIG_CONSUMER_DEFINE(_name, _check, _apply)                                      \
	static const STRUCT_SECTION_ITERABLE(remappr_config_consumer, _name) = {                   \
		.check = (_check),                                                                 \
		.apply = (_apply),                                                                 \
	}

/** Every consumer's check of @p blob: 0, or the first refusal. */
int remappr_config_consumers_check(const uint8_t *blob, size_t len);

/** Hand @p blob (NULL / 0 = the defaults) to every consumer. */
void remappr_config_consumers_apply(const uint8_t *blob, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONFIG_CONSUMER_H_ */
