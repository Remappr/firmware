/*
 * Remappr behavior engine — tap-dance + leader sequences (§43.4/§43.5) (split out of behavior.c for navigability;
 * see behavior_internal.h). Built with the sequences family
 * (CONFIG_REMAPPR_BEHAVIOR_SEQUENCES). Pure C; all engine state lives in the caller-owned
 * struct remappr_engine. Functions crossing the core boundary use the eng_
 * prefix and are declared in behavior_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

#include <string.h>

/* ---- tap-dance (§43.4) ----------------------------------------------------
 *
 * A tap-dance counts presses of one position within an inter-tap window. The
 * window restarts on each tap; when it lapses (or another key interrupts), the
 * dance runs sub[count-1] (clamped to the last sub): held until the key's release
 * if it is still down, else as a complete tap. The position's `down` tells which;
 * it is clear on one that only borrows the position (an encoder, a combo, a
 * leader sequence), so those stay complete taps.
 */

static uint32_t tapdance_window_us(struct remappr_engine *e,
				   const struct remappr_behavior *bh)
{
	uint16_t ms = bh->tapping_term_ms != 0U ? bh->tapping_term_ms
						: e->km->default_tapping_term_ms;
	return MS_US(ms);
}

void eng_start_tapdance(struct remappr_engine *e, uint16_t pos,
			   const struct remappr_behavior *bh, uint32_t now)
{
	e->td.active = true;
	e->td.position = pos;
	e->td.bh = *bh;
	e->td.count = 1U;
	e->td.deadline_us = now + tapdance_window_us(e, bh);
}

void eng_resolve_tapdance(struct remappr_engine *e)
{
	struct remappr_tapdance td = e->td; /* copy: apply may re-enter */
	uint8_t idx;
	const struct remappr_behavior *sub;

	e->td.active = false;

	if (td.bh.sub_count == 0U) {
		return;
	}
	idx = (uint8_t)(td.count - 1U);
	if (idx >= td.bh.sub_count) {
		idx = (uint8_t)(td.bh.sub_count - 1U); /* clamp to last */
	}
	sub = remappr_keymap_sub(e->km, &td.bh, idx);
	if (sub == NULL) {
		return;
	}

	const bool held = e->pos[td.position].down;
	struct remappr_key_event ev = {
		.position = td.position,
		.pressed = true,
		.time_us = e->now_us,
	};

	eng_apply_behavior(e, td.position, sub, &ev, e->last_input_us, e->have_input);
	if (held) {
		return; /* its release undoes it, as any key's */
	}
	eng_one_shot_release(e, td.position);
	e->pos[td.position].last_release_us = e->now_us;
}

/* Handle an event while a tap-dance is counting. */
void eng_handle_tapdance(struct remappr_engine *e,
			    const struct remappr_key_event *ev)
{
	struct remappr_tapdance *td = &e->td;

	if (ev->position == td->position) {
		e->pos[ev->position].down = ev->pressed;
		if (ev->pressed) {
			td->count++;
			td->deadline_us = ev->time_us +
					  tapdance_window_us(e, &td->bh);
		}
		/* A release just awaits more taps or the window. */
		return;
	}

	/* Another key pressed => the dance ends now; then process that key. */
	if (ev->pressed) {
		eng_resolve_tapdance(e);
		eng_process_event(e, ev);
		return;
	}

	/* Release of some other (pre-existing) key: handle it, keep dancing. */
	eng_on_release(e, ev);
}

/* ---- leader sequences (§43.5) -------------------------------------------- */

void eng_start_leader(struct remappr_engine *e, uint16_t pos,
			 const struct remappr_behavior *bh, uint32_t now)
{
	/* `tap` carries the per-key window in ms (0 => keymap default). */
	uint16_t ms = bh->tap != 0U ? (uint16_t)bh->tap
				    : e->km->default_tapping_term_ms;

	e->leader.active = true;
	e->leader.position = pos;
	e->leader.len = 0U;
	e->leader.window_us = MS_US(ms);
	e->leader.deadline_us = now + e->leader.window_us;
}

void eng_leader_cancel(struct remappr_engine *e)
{
	/* Captured keys never typed (they were swallowed), so there is nothing
	 * to retract — just close the sequence. */
	e->leader.active = false;
	e->leader.len = 0U;
}

/* Fire a matched sequence's output as one complete tap, owned by the leader
 * position (mirrors resolve_tapdance's apply+release). */
static void leader_fire(struct remappr_engine *e,
			const struct remappr_behavior *out)
{
	struct remappr_behavior bh = *out; /* copy: apply may re-enter */
	uint16_t pos = e->leader.position;
	struct remappr_key_event ev = {
		.position = pos,
		.pressed = true,
		.time_us = e->now_us,
	};

	e->leader.active = false;
	e->leader.len = 0U;

	eng_apply_behavior(e, pos, &bh, &ev, e->last_input_us, e->have_input);
	eng_one_shot_release(e, pos);
}

/* The HID usage a pressed key contributes to a leader sequence, or 0 if the key
 * is not a plain typing key (which aborts the sequence). */
static uint8_t leader_usage_of(struct remappr_engine *e, uint16_t pos)
{
	const struct remappr_behavior *bh = eng_resolve_cell(e, pos);

	if (bh == NULL) {
		return 0U;
	}
	switch (bh->type) {
	case REMAPPR_BH_KEY:
	case REMAPPR_BH_MOD_TAP:
	case REMAPPR_BH_LAYER_TAP:
	case REMAPPR_BH_AUTO_SHIFT:
		return (uint8_t)bh->tap;
	default:
		return 0U;
	}
}

void eng_handle_leader(struct remappr_engine *e,
			  const struct remappr_key_event *ev)
{
	uint8_t usage;
	bool prefix = false;

	/* Releases run the ordinary release path: a key captured into the
	 * sequence never went down (its press was swallowed), so its release is a
	 * no-op there — but a key held from BEFORE the leader opened (a modifier,
	 * a momentary layer) must still retract its output, or it stays stuck. */
	if (!ev->pressed) {
		eng_on_release(e, ev);
		return;
	}

	usage = leader_usage_of(e, ev->position);
	if (usage == 0U || e->leader.len >= REMAPPR_BEHAVIOR_LEADER_MAX) {
		eng_leader_cancel(e);
		return;
	}

	e->leader.buf[e->leader.len++] = usage;
	e->leader.deadline_us = ev->time_us + e->leader.window_us;

	for (uint8_t i = 0; i < e->km->num_leaders; i++) {
		const struct remappr_leader_seq *s = &e->km->leaders[i];
		bool match = s->num_usages >= e->leader.len;

		for (uint8_t k = 0; match && k < e->leader.len; k++) {
			if (s->usages[k] != e->leader.buf[k]) {
				match = false;
			}
		}
		if (!match) {
			continue;
		}
		if (s->num_usages == e->leader.len) {
			leader_fire(e, &s->output); /* exact match */
			return;
		}
		prefix = true; /* buffer is a proper prefix of this sequence */
	}

	if (!prefix) {
		eng_leader_cancel(e); /* no sequence starts with this buffer */
	}
}

