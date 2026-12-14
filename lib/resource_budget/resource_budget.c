/*
 * Remappr resource budget — static/memory slice of §15. Pure C.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/resource_budget.h>

void remappr_budget_from_keymap(const struct remappr_keymap *km,
				const struct remappr_config_pools *pools,
				struct remappr_resource_budget *out)
{
	out->cells.used = (uint32_t)km->num_layers * (uint32_t)km->num_positions;
	out->cells.capacity = pools->cells_cap;

	out->combos.used = km->num_combos;
	out->combos.capacity = pools->combos_cap;

	out->subs.used = km->num_subs;
	out->subs.capacity = pools->subs_cap;

	out->macros.used = km->num_macros;
	out->macros.capacity = pools->macros_cap;

	out->conditionals.used = km->num_conditionals;
	out->conditionals.capacity = pools->conditionals_cap;

	out->key_overrides.used = km->num_key_overrides;
	out->key_overrides.capacity = pools->key_overrides_cap;

	out->leaders.used = km->num_leaders;
	out->leaders.capacity = pools->leaders_cap;

	out->encoders.used = km->num_encoders;
	out->encoders.capacity = pools->encoders_cap;

	out->sliders.used = km->num_sliders;
	out->sliders.capacity = pools->sliders_cap;
}

/* Iteration order matches struct layout so "first overflow" is deterministic. */
static const struct {
	const char *name;
	size_t offset;
} budget_items[] = {
	{ "cells",         offsetof(struct remappr_resource_budget, cells) },
	{ "combos",        offsetof(struct remappr_resource_budget, combos) },
	{ "subs",          offsetof(struct remappr_resource_budget, subs) },
	{ "macros",        offsetof(struct remappr_resource_budget, macros) },
	{ "conditionals",  offsetof(struct remappr_resource_budget, conditionals) },
	{ "key_overrides", offsetof(struct remappr_resource_budget, key_overrides) },
	{ "leaders",       offsetof(struct remappr_resource_budget, leaders) },
	{ "encoders",      offsetof(struct remappr_resource_budget, encoders) },
	{ "sliders",       offsetof(struct remappr_resource_budget, sliders) },
};

const char *remappr_budget_overflow(const struct remappr_resource_budget *b)
{
	for (size_t i = 0; i < sizeof(budget_items) / sizeof(budget_items[0]); i++) {
		const struct remappr_resource_item *item =
			(const struct remappr_resource_item *)((const uint8_t *)b +
							       budget_items[i].offset);

		if (item->used > item->capacity) {
			return budget_items[i].name;
		}
	}
	return NULL;
}

bool remappr_budget_ok(const struct remappr_resource_budget *b)
{
	return remappr_budget_overflow(b) == NULL;
}

int remappr_budget_check(const struct remappr_keymap *km,
			 const struct remappr_config_pools *pools,
			 struct remappr_resource_budget *out)
{
	remappr_budget_from_keymap(km, pools, out);
	return remappr_budget_ok(out) ? REMAPPR_CONFIG_OK : REMAPPR_CONFIG_ERR_BUDGET;
}
