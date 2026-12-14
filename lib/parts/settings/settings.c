// Pattern check: no GoF pattern (-) — rejected — lookups and range rules over a descriptor table, guard clauses only.
/*
 * Remappr sensor settings — value rules and config validation
 * (docs/plans/sensor-settings-plan.md §2, §4): find a setting or procedure in an
 * adapter's descriptor, check and snap a value against its type, and check a
 * config's TBL_SENSOR entries against the sensors present.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <remappr/config_blob.h>
#include <remappr/part.h>

int remappr_part_setting_index(const struct remappr_part_desc *desc, uint8_t id)
{
	for (uint8_t i = 0; i < desc->setting_count; i++) {
		if (desc->settings[i].id == id) {
			return i;
		}
	}
	return -1;
}

const struct remappr_part_setting *
remappr_part_setting_find(const struct remappr_part_desc *desc, uint8_t id)
{
	const int i = remappr_part_setting_index(desc, id);

	return (i < 0) ? NULL : &desc->settings[i];
}

const struct remappr_part_procedure *
remappr_part_procedure_find(const struct remappr_part_desc *desc, uint8_t id)
{
	for (uint8_t i = 0; i < desc->procedure_count; i++) {
		if (desc->procedures[i].id == id) {
			return &desc->procedures[i];
		}
	}
	return NULL;
}

/* The position of option @p value in @p s, or -1. */
static int option_index(const struct remappr_part_setting *s, int32_t value)
{
	for (uint8_t i = 0; i < s->option_count && i < REMAPPR_PART_OPTIONS_MAX; i++) {
		if (s->options[i] == value) {
			return i;
		}
	}
	return -1;
}

int remappr_part_value_check(const struct remappr_part_setting *s, int32_t value)
{
	switch (s->type) {
	case REMAPPR_PART_TYPE_BOOL:
		return (value == 0 || value == 1) ? 0 : -EINVAL;
	case REMAPPR_PART_TYPE_INT:
		return (value >= s->min && value <= s->max) ? 0 : -EINVAL;
	case REMAPPR_PART_TYPE_ENUM:
		return (option_index(s, value) >= 0) ? 0 : -EINVAL;
	default:
		return -EINVAL;
	}
}

int32_t remappr_part_value_snap(const struct remappr_part_setting *s, int32_t value)
{
	if (s->type != REMAPPR_PART_TYPE_INT) {
		return value;
	}
	if (value <= s->min) {
		return s->min;
	}
	if (value >= s->max) {
		return s->max;
	}
	if (s->step <= 1) {
		return value;
	}

	const int64_t k = ((int64_t)value - s->min + s->step / 2) / s->step;
	const int64_t snapped = (int64_t)s->min + k * s->step;

	/* The nearest step past max rounds down to the last one inside. */
	return (int32_t)((snapped > s->max) ? snapped - s->step : snapped);
}

bool remappr_part_value_gated(const struct remappr_part_setting *s, int32_t value)
{
	if (s->type != REMAPPR_PART_TYPE_ENUM ||
	    !(s->flags & REMAPPR_PART_FLAG_NEEDS_PROCEDURE)) {
		return false;
	}

	const int i = option_index(s, value);

	return i >= 0 && (s->gated_mask & (1U << i)) != 0U;
}

/* Does an entry before @p i name the same part, setting and channel? */
static bool seen_before(const struct remappr_part_entry *e, uint16_t i)
{
	for (uint16_t j = 0; j < i; j++) {
		if (e[j].sensor == e[i].sensor && e[j].id == e[i].id && e[j].ch == e[i].ch) {
			return true;
		}
	}
	return false;
}

static int entry_check(const struct remappr_part_entry *e, remappr_part_desc_at_fn desc_at,
		       const void *ctx, uint8_t sensor_count)
{
	if (e->sensor >= sensor_count) {
		return REMAPPR_CONFIG_ERR_REFERENCE;
	}

	const struct remappr_part_desc *d = desc_at(ctx, e->sensor);
	const struct remappr_part_setting *s = remappr_part_setting_find(d, e->id);

	if (s == NULL || (s->flags & REMAPPR_PART_FLAG_PERSONALITY)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if (e->ch >= remappr_part_channels(d) || (e->ch != 0U && !remappr_part_per_channel(s))) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	return (remappr_part_value_check(s, e->value) == 0) ? REMAPPR_CONFIG_OK
								: REMAPPR_CONFIG_ERR_BOUNDS;
}

int remappr_part_entries_check_at(const struct remappr_part_entry *entries, uint16_t count,
				  remappr_part_desc_at_fn desc_at, const void *ctx,
				  uint8_t sensor_count)
{
	for (uint16_t i = 0; i < count; i++) {
		const int rc = entry_check(&entries[i], desc_at, ctx, sensor_count);

		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}
		if (seen_before(entries, i)) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
	}
	return REMAPPR_CONFIG_OK;
}

/* remappr_part_entries_check's array, read by index. */
static const struct remappr_part_desc *array_at(const void *ctx, uint8_t index)
{
	const struct remappr_part_desc *const *sensors = ctx;

	return sensors[index];
}

int remappr_part_entries_check(const struct remappr_part_entry *entries,
				 uint16_t count,
				 const struct remappr_part_desc *const *sensors,
				 uint8_t sensor_count)
{
	return remappr_part_entries_check_at(entries, count, array_at, sensors, sensor_count);
}
