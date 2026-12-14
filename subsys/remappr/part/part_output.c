/*
 * Dimmable output parts (<remappr/part_output.h>): the shared adapter body.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/part_output.h>

struct remappr_power_output *remappr_part_output_sleep(struct remappr_part_output_state *st)
{
	if (!st->inited) {
		remappr_power_output_init(&st->sleep);
		st->level = REMAPPR_POWER_ACTIVE;
		st->inited = true;
	}
	return &st->sleep;
}

void remappr_part_output_apply(struct remappr_part_output_state *st)
{
	const struct remappr_power_output *o = remappr_part_output_sleep(st);

	const uint8_t pct = remappr_power_output_pct(st->level, o->mode, o->dim_pct);

	if (st->apply_to != NULL) {
		st->apply_to(st->user, pct);
		return;
	}
	st->apply(pct);
}

int remappr_part_output_get(struct remappr_part_output_state *st, uint8_t id, int32_t *value)
{
	return remappr_power_output_get(remappr_part_output_sleep(st), id, value);
}

int remappr_part_output_set(struct remappr_part_output_state *st, uint8_t id, int32_t value,
			    int32_t *applied)
{
	const int err = remappr_power_output_set(remappr_part_output_sleep(st), id, value);

	if (err != 0) {
		return err;
	}
	*applied = value;
	remappr_part_output_apply(st);
	return 0;
}

int remappr_part_output_power(struct remappr_part_output_state *st,
			      enum remappr_power_level level)
{
	(void)remappr_part_output_sleep(st);
	st->level = level;
	remappr_part_output_apply(st);
	return 0;
}
