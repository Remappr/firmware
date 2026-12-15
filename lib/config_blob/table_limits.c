/*
 * GET_TABLE_LIMITS / GET_OP_SUPPORT page encoders. See table_limits.h.
 *
 * Limits come from the decode pools the node hands the config decoder and from
 * the engine's compile-time bounds, so a limit reported here is the one the
 * decoder and VALIDATE enforce.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <remappr/behavior.h>
#include <remappr/table_limits.h>
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
#include <remappr/autocorrect.h>
#endif

#define REC_LEN (1U + REMAPPR_TLIM_REC_BODY)

/* Walks the records in order and writes those from `start` on while they fit. */
struct pager {
	uint16_t start;
	uint16_t idx;   /* records walked so far (becomes the total)  */
	uint16_t count; /* records written                           */
	uint8_t *out;
	size_t   room;
	bool     full;
};

static void put_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
	put_u16(p, (uint16_t)v);
	put_u16(p + 2, (uint16_t)(v >> 16));
}

/* Append one record body (REMAPPR_TLIM_REC_BODY bytes) if it falls in the page. */
static void rec(struct pager *g, const uint8_t *body)
{
	if (g->idx >= g->start && !g->full) {
		if (g->room < REC_LEN) {
			g->full = true;
		} else {
			g->out[0] = (uint8_t)REMAPPR_TLIM_REC_BODY;
			memcpy(&g->out[1], body, REMAPPR_TLIM_REC_BODY);
			g->out += REC_LEN;
			g->room -= REC_LEN;
			g->count++;
		}
	}
	g->idx++;
}

static void lim(struct pager *g, uint8_t table, uint8_t res, uint8_t unit,
		uint8_t kind, uint32_t max)
{
	uint8_t b[REMAPPR_TLIM_REC_BODY] = {table, res, unit, kind};

	put_u32(&b[4], max);
	rec(g, b);
}

/* Common spellings. */
#define POOL(g, t, n)    lim(g, t, REMAPPR_TLIM_RES_PRIMARY, REMAPPR_TLIM_UNIT_COUNT, \
			     REMAPPR_TLIM_KIND_POOL, n)
#define AGG(g, t, n)     lim(g, t, REMAPPR_TLIM_RES_AGGREGATE, REMAPPR_TLIM_UNIT_COUNT, \
			     REMAPPR_TLIM_KIND_POOL, n)
#define PER_ITEM(g, t, n) lim(g, t, REMAPPR_TLIM_RES_PER_ITEM, REMAPPR_TLIM_UNIT_COUNT, \
			      REMAPPR_TLIM_KIND_PER_ITEM, n)
#define DEPTH(g, t, n)   lim(g, t, REMAPPR_TLIM_RES_DEPTH, REMAPPR_TLIM_UNIT_DEPTH, \
			     REMAPPR_TLIM_KIND_CONSTRAINT, n)
#define VERSION(g, t, n) lim(g, t, REMAPPR_TLIM_RES_VERSION, REMAPPR_TLIM_UNIT_COUNT, \
			     REMAPPR_TLIM_KIND_CONSTRAINT, n)

/* A table is supported when its pool is built: backed, or sized (a check-only
 * pools struct carries capacities with no backing). Built out: NULL and 0. */
#define HAS(ptr, cap) ((ptr) != NULL || (cap) > 0U)

static uint32_t umin(uint32_t a, uint32_t b)
{
	return (a < b) ? a : b;
}

/* Walk every record in (table, resource) order. */
static void walk_limits(struct pager *g, const struct remappr_config_pools *p)
{
	lim(g, REMAPPR_TLIM_TBL_GLOBAL, REMAPPR_TLIM_RES_DEPTH, REMAPPR_TLIM_UNIT_DEPTH,
	    REMAPPR_TLIM_KIND_CONSTRAINT, REMAPPR_BEHAVIOR_COMPOSITE_DEPTH);
	lim(g, REMAPPR_TLIM_TBL_GLOBAL, REMAPPR_TLIM_RES_LAYERS, REMAPPR_TLIM_UNIT_COUNT,
	    REMAPPR_TLIM_KIND_CONSTRAINT, REMAPPR_BEHAVIOR_LAYER_STACK);

	POOL(g, REMAPPR_TBL_BINDING, p->cells_cap);
	POOL(g, REMAPPR_TBL_BEHAVIOR, p->behaviors_cap);

	if (HAS(p->combos, p->combos_cap)) {
		/* The engine runs at most COMBO_MAX, whatever the pool holds. */
		POOL(g, REMAPPR_TBL_COMBO, umin(p->combos_cap, REMAPPR_BEHAVIOR_COMBO_MAX));
		AGG(g, REMAPPR_TBL_COMBO, p->combo_positions_cap);
		PER_ITEM(g, REMAPPR_TBL_COMBO, REMAPPR_BEHAVIOR_COMBO_KEYS);
	}
	if (HAS(p->macros, p->macros_cap)) {
		POOL(g, REMAPPR_TBL_MACRO, p->macros_cap);
		AGG(g, REMAPPR_TBL_MACRO, p->macro_steps_cap);
		PER_ITEM(g, REMAPPR_TBL_MACRO, p->macro_steps_cap);
		DEPTH(g, REMAPPR_TBL_MACRO, REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH);
#if REMAPPR_BEHAVIOR_HAS_MACROS
		lim(g, REMAPPR_TBL_MACRO, REMAPPR_TLIM_RES_REC_SLOTS, REMAPPR_TLIM_UNIT_COUNT,
		    REMAPPR_TLIM_KIND_CONSTRAINT, REMAPPR_BEHAVIOR_DYNMACRO_SLOTS);
		lim(g, REMAPPR_TBL_MACRO, REMAPPR_TLIM_RES_REC_LEN, REMAPPR_TLIM_UNIT_COUNT,
		    REMAPPR_TLIM_KIND_CONSTRAINT, REMAPPR_BEHAVIOR_DYNMACRO_STEPS);
#endif
		VERSION(g, REMAPPR_TBL_MACRO, 2U); /* TBL_MACRO v1 and v2 decode */
	}
	if (HAS(p->subs, p->subs_cap)) {
		POOL(g, REMAPPR_TBL_SUBS, p->subs_cap);
		DEPTH(g, REMAPPR_TBL_SUBS, REMAPPR_BEHAVIOR_COMPOSITE_DEPTH);
	}
	if (HAS(p->conditionals, p->conditionals_cap)) {
		/* cond_active is a u32 mask: rules past the 32nd never run. */
		POOL(g, REMAPPR_TBL_CONDITIONAL, umin(p->conditionals_cap, 32U));
		AGG(g, REMAPPR_TBL_CONDITIONAL, p->conditional_if_cap);
		PER_ITEM(g, REMAPPR_TBL_CONDITIONAL, umin(p->conditional_if_cap, UINT8_MAX));
	}
	if (HAS(p->key_overrides, p->key_overrides_cap)) {
		POOL(g, REMAPPR_TBL_KEY_OVERRIDE, p->key_overrides_cap);
	}
	if (HAS(p->leaders, p->leaders_cap)) {
		POOL(g, REMAPPR_TBL_LEADER, p->leaders_cap);
		AGG(g, REMAPPR_TBL_LEADER, p->leader_usages_cap);
		PER_ITEM(g, REMAPPR_TBL_LEADER, REMAPPR_BEHAVIOR_LEADER_MAX);
	}
	if (HAS(p->trigger_positions, p->trigger_positions_cap)) {
		/* One list per positional-hold behavior record. */
		POOL(g, REMAPPR_TBL_POSHOLD, p->behaviors_cap);
		AGG(g, REMAPPR_TBL_POSHOLD, p->trigger_positions_cap);
		PER_ITEM(g, REMAPPR_TBL_POSHOLD, umin(p->trigger_positions_cap, UINT8_MAX));
	}
	if (HAS(p->encoders, p->encoders_cap)) {
		POOL(g, REMAPPR_TBL_ENCODER, p->encoders_cap);
	}
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
	/* The trie lives in the blob. There is no separate entry pool. */
	PER_ITEM(g, REMAPPR_TBL_AUTOCORRECT, REMAPPR_AUTOCORRECT_MAX_TYPO);
	VERSION(g, REMAPPR_TBL_AUTOCORRECT, 1U);
#endif
	if (HAS(p->sliders, p->sliders_cap)) {
		POOL(g, REMAPPR_TBL_SLIDER, p->sliders_cap);
	}
#if defined(CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS) && \
	(CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0)
	POOL(g, REMAPPR_TBL_ALT_REPEAT, CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS);
	VERSION(g, REMAPPR_TBL_ALT_REPEAT, 1U);
#endif
	/* The directory is opaque: any build that stores a blob keeps its bytes.
	 * The count is the u16 wire ceiling; the config size bounds it in practice. */
	lim(g, REMAPPR_TLIM_TBL_DEF_DIR, REMAPPR_TLIM_RES_PRIMARY, REMAPPR_TLIM_UNIT_COUNT,
	    REMAPPR_TLIM_KIND_CONSTRAINT, UINT16_MAX);
	VERSION(g, REMAPPR_TLIM_TBL_DEF_DIR, 1U);
}

static int finish(const struct pager *g, uint16_t start, uint8_t *buf)
{
	if (g->count == 0U && start < g->idx) {
		return -1; /* a record is due and does not fit */
	}
	buf[0] = (uint8_t)REMAPPR_TLIM_VERSION;
	put_u16(&buf[1], g->idx);
	put_u16(&buf[3], start);
	put_u16(&buf[5], g->count);
	return (int)(REMAPPR_TLIM_HDR_LEN + (size_t)g->count * REC_LEN);
}

int remappr_table_limits_page(const struct remappr_config_pools *pools,
			      uint16_t start, uint8_t *buf, size_t cap)
{
	if (pools == NULL || buf == NULL || cap < REMAPPR_TLIM_HDR_LEN) {
		return -1;
	}

	struct pager g = {.start = start, .out = buf + REMAPPR_TLIM_HDR_LEN,
			  .room = cap - REMAPPR_TLIM_HDR_LEN};

	walk_limits(&g, pools);
	return finish(&g, start, buf);
}

#define PERIPH_KINDS ((unsigned int)REMAPPR_PERIPH_RAWHID + 1U)

int remappr_op_support_page(uint32_t periph_kinds, uint16_t start, uint8_t *buf,
			    size_t cap)
{
	if (buf == NULL || cap < REMAPPR_TLIM_HDR_LEN) {
		return -1;
	}

	struct pager g = {.start = start, .out = buf + REMAPPR_TLIM_HDR_LEN,
			  .room = cap - REMAPPR_TLIM_HDR_LEN};

	for (unsigned int k = 0; k < PERIPH_KINDS; k++) {
		const bool ok = (periph_kinds & (1UL << k)) != 0U;
		uint8_t b[REMAPPR_TLIM_REC_BODY] = {
			REMAPPR_OP_DOMAIN_PERIPHERAL, (uint8_t)k,
			ok ? REMAPPR_OP_FLAG_AVAILABLE : 0U,
			ok ? 0U : REMAPPR_OP_MISSING_DRIVER,
		};

		/* arg_min 0 .. arg_max: the encoding bound; per-driver ranges are not reported. */
		put_u16(&b[6], UINT16_MAX);
		rec(&g, b);
	}
	return finish(&g, start, buf);
}
