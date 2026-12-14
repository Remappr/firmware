// Pattern check: Observer (Tier 1) — applied — walks the link-time consumer list (subsys/remappr/config_consumer/include/remappr/config_consumer.h).
/*
 * Remappr config consumers: the walk over every registered consumer.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_consumer.h>

int remappr_config_consumers_check(const uint8_t *blob, size_t len)
{
	STRUCT_SECTION_FOREACH(remappr_config_consumer, c) {
		const int rc = (c->check != NULL) ? c->check(blob, len) : 0;

		if (rc != 0) {
			return rc;
		}
	}
	return 0;
}

void remappr_config_consumers_apply(const uint8_t *blob, size_t len)
{
	STRUCT_SECTION_FOREACH(remappr_config_consumer, c) {
		c->apply(blob, len);
	}
}
