/*
 * Remappr config blob — store gates shared by the images (audit 2026-11 E #27,
 * #30). The keyboard's kind check, and one check of the tables more than one
 * image reads, so every image refuses the same malformed table at VALIDATE
 * instead of one refusing it and another applying its defaults in silence.
 * Pure C over the decoders, unit-tested on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — a guard-clause chain over the existing per-table decoders

#include <string.h>

#include <zephyr/sys/util.h>

#include <remappr/byte_order.h>
#include <remappr/config_blob.h>
#include <remappr/radio_settings.h>
#include "keymap_decode_internal.h"

int remappr_config_check_keyboard(const uint8_t *buf, size_t len)
{
	enum remappr_personality p = REMAPPR_PERSONALITY_UNKNOWN;
	int rc = remappr_config_decode_personality(buf, len, &p);
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	/* UNKNOWN (absent or 0) is a keyboard config from before TBL_PERSONALITY,
	 * or the built-in keymap the keyboard seeds itself. */
	if (p != REMAPPR_PERSONALITY_UNKNOWN && p != REMAPPR_PERSONALITY_KEYBOARD_NODE) {
		return REMAPPR_CONFIG_ERR_DEVICE;
	}
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LAYER, &ver, &data, &dlen) ||
	    !remappr_blob_find_table(buf, len, REMAPPR_TBL_BINDING, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	return REMAPPR_CONFIG_OK;
}

/* The most sides a side map may hold (CONFIG_REMAPPR_KB_CLUSTER_SIDES' range). */
#define CLUSTER_SIDES_MAX 16U

int remappr_config_check_geometry(const uint8_t *buf, size_t len, uint16_t positions,
				  uint16_t parent_positions)
{
	struct remappr_cluster_side sides[CLUSTER_SIDES_MAX];
	struct remappr_cluster_side_range end;
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;
	uint8_t count;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LAYER, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (dlen < 4U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	const uint16_t keymap = rd_u16(&data[2]);

	if (keymap == positions) {
		return REMAPPR_CONFIG_OK;
	}
	if (remappr_config_decode_cluster_sides(buf, len, sides, ARRAY_SIZE(sides), &count) !=
	    REMAPPR_CONFIG_OK) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if (count == 0U) {
		return (parent_positions == positions) ? REMAPPR_CONFIG_OK
						       : REMAPPR_CONFIG_ERR_BOUNDS;
	}
	(void)remappr_cluster_side_range(sides, count, 0xFFU, &end); /* no such side: the end */
	for (uint8_t i = 0; i < count && end.position_base <= keymap; i++) {
		if ((uint32_t)sides[i].rows * sides[i].cols == positions) {
			return REMAPPR_CONFIG_OK;
		}
	}
	return REMAPPR_CONFIG_ERR_BOUNDS;
}

/* TBL_BEHAVIOR / TBL_SUBS records: u16 count, then 16-byte records with the
 * type at byte 0 and `tap` at bytes 4..5 (keymap_decode.c). */
#define BEHAVIOR_REC_LEN 16U

static int check_verb_table(const uint8_t *buf, size_t len, uint16_t id, uint8_t type,
			    uint32_t verbs)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, id, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	const uint16_t count = rd_u16(&data[0]);

	if ((uint32_t)count * BEHAVIOR_REC_LEN > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	for (uint16_t i = 0; i < count; i++) {
		const uint8_t *r = &data[2U + (uint32_t)i * BEHAVIOR_REC_LEN];
		const uint16_t verb = rd_u16(&r[4]);

		if (r[0] != type) {
			continue;
		}
		if (verb >= 32U || (verbs & (1UL << verb)) == 0U) {
			return REMAPPR_CONFIG_ERR_CAPABILITY;
		}
	}
	return REMAPPR_CONFIG_OK;
}

int remappr_config_check_verbs(const uint8_t *buf, size_t len, uint8_t type, uint32_t verbs)
{
	int rc = check_verb_table(buf, len, REMAPPR_TBL_BEHAVIOR, type, verbs);

	return (rc != REMAPPR_CONFIG_OK)
		       ? rc
		       : check_verb_table(buf, len, REMAPPR_TBL_SUBS, type, verbs);
}

int remappr_config_check_peripherals(const uint8_t *buf, size_t len, uint32_t kinds)
{
	return remappr_config_check_verbs(buf, len, REMAPPR_BH_PERIPHERAL, kinds);
}

/* A TBL_BEHAVIOR-format table holds no record of a type whose family this
 * image built out (the same walk as check_verb_table). */
static int check_family_records(const uint8_t *buf, size_t len, uint16_t id)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, id, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	const uint16_t count = rd_u16(&data[0]);

	if ((uint32_t)count * BEHAVIOR_REC_LEN > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	for (uint16_t i = 0; i < count; i++) {
		const uint8_t type = data[2U + (uint32_t)i * BEHAVIOR_REC_LEN];

		/* Built, and every host output it needs is counted
		 * (CONFIG_REMAPPR_BEHAVIOR_OUTPUT_*). */
		if (!remappr_behavior_type_present(type) ||
		    (remappr_behavior_requires(type) & ~REMAPPR_BEHAVIOR_OUTPUTS) != 0U) {
			return REMAPPR_CONFIG_ERR_CAPABILITY;
		}
	}
	return REMAPPR_CONFIG_OK;
}

/* A table only a built-out family reads may be absent or empty (u16 count 0,
 * as every one of them starts), never carry an entry. */
static int check_family_table(const uint8_t *buf, size_t len, uint16_t id)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, id, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	return (rd_u16(&data[0]) == 0U) ? REMAPPR_CONFIG_OK : REMAPPR_CONFIG_ERR_REFERENCE;
}

/* The keymap tables each family reads (TBL_SUBS and TBL_NAMES are core). */
static const struct {
	uint16_t id;
	bool built;
} family_tables[] = {
	{REMAPPR_TBL_POSHOLD, REMAPPR_BEHAVIOR_HAS_TAP_HOLD},
	{REMAPPR_TBL_COMBO, REMAPPR_BEHAVIOR_HAS_COMBOS},
	{REMAPPR_TBL_MACRO, REMAPPR_BEHAVIOR_HAS_MACROS},
	{REMAPPR_TBL_LEADER, REMAPPR_BEHAVIOR_HAS_SEQUENCES},
	{REMAPPR_TBL_CONDITIONAL, REMAPPR_BEHAVIOR_HAS_CONDITIONALS},
	{REMAPPR_TBL_KEY_OVERRIDE, REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES},
};

int remappr_config_check_families(const uint8_t *buf, size_t len)
{
#if CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0
	int alt_rc = kmd_decode_alt_repeat(buf, len, NULL);

	if (alt_rc != REMAPPR_CONFIG_OK) {
		return alt_rc;
	}
#else
	/* Empty overrides also change behavior, so reject even a zero count. */
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (remappr_blob_find_table(buf, len, REMAPPR_TBL_ALT_REPEAT, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_ERR_CAPABILITY;
	}
#endif
	int rc = check_family_records(buf, len, REMAPPR_TBL_BEHAVIOR);

	rc = (rc != REMAPPR_CONFIG_OK) ? rc : check_family_records(buf, len, REMAPPR_TBL_SUBS);
	for (size_t i = 0; rc == REMAPPR_CONFIG_OK && i < ARRAY_SIZE(family_tables); i++) {
		if (!family_tables[i].built) {
			rc = check_family_table(buf, len, family_tables[i].id);
		}
	}
	return rc;
}

/* TBL_MACRO (decode_macros.c): u16 count, then per macro u16 num_steps (v2
 * adds u8 flags + u8 reserved) and 4-byte steps: u8 op, u8 pad, u16 arg. */
#define MACRO_STEP_LEN 4U
#define CALL_DEPTH     REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH

/* One pass over every CALL step: raise each macro's nested-call count to one
 * past its target's, saturating one past the limit. */
static int relax_macro_calls(const uint8_t *data, uint32_t dlen, uint32_t hdr,
			     uint8_t *nested)
{
	const uint16_t count = rd_u16(&data[0]);
	uint32_t off = 2U;

	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < hdr) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}

		const uint16_t ns = rd_u16(&data[off]);

		off += hdr;
		if ((uint32_t)ns * MACRO_STEP_LEN > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		for (uint16_t k = 0; k < ns; k++, off += MACRO_STEP_LEN) {
			const uint16_t target = rd_u16(&data[off + 2U]);

			if (data[off] != REMAPPR_MACRO_CALL) {
				continue;
			}
			if (CALL_DEPTH == 0 || target >= count) {
				return REMAPPR_CONFIG_ERR_REFERENCE;
			}
			nested[i] = MAX(nested[i], MIN(nested[target] + 1, CALL_DEPTH + 1));
		}
	}
	return REMAPPR_CONFIG_OK;
}

/* After pass p every count is at least min(its longest chain, p) and never
 * more than a real walk's length, so CALL_DEPTH + 1 passes push any chain
 * deeper than the limit, and any cycle, past it. */
int remappr_config_check_macro_calls(const uint8_t *buf, size_t len, uint8_t *nested,
				     uint16_t cap)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;
	int rc = REMAPPR_CONFIG_OK;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_MACRO, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	const uint16_t count = rd_u16(&data[0]);

	if (count > cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	memset(nested, 0, count);
	for (int pass = 0; rc == REMAPPR_CONFIG_OK && pass <= CALL_DEPTH; pass++) {
		rc = relax_macro_calls(data, dlen, (ver >= 2U) ? 4U : 2U, nested);
	}
	for (uint16_t i = 0; rc == REMAPPR_CONFIG_OK && i < count; i++) {
		rc = (nested[i] > CALL_DEPTH) ? REMAPPR_CONFIG_ERR_REFERENCE : rc;
	}
	return rc;
}

static int check_radio(const uint8_t *buf, size_t len)
{
	struct remappr_radio_settings rs;

	return remappr_config_decode_radio(buf, len, &rs);
}

static int check_mouse(const uint8_t *buf, size_t len, uint8_t accel_points)
{
	struct remappr_mouse_accel_point pts[REMAPPR_SHARED_ACCEL_POINTS_MAX];
	struct remappr_mouse_config c;
	uint32_t cap = MIN(accel_points, REMAPPR_SHARED_ACCEL_POINTS_MAX);

	return remappr_config_decode_mouse(buf, len, pts, cap, &c);
}

/* Framing, the record count against the image's pool, each position inside
 * the table's declared space (the decoder's rules), and inside the positions
 * the image has. Records are walked in place: no pool is needed to check. */
static int check_actions(const uint8_t *buf, size_t len,
			 const struct remappr_config_shared_rules *r)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_ACTION_BINDING, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK;
	}

	uint16_t count = 0U;
	uint16_t space = 0U;
	/* The decoder's version and framing rules, with no pool: it stops at the
	 * pool check (ERR_BOUNDS) before it writes a record. */
	int rc = remappr_config_decode_actions(buf, len, NULL, 0U, &count, &space);

	if (rc != REMAPPR_CONFIG_OK && rc != REMAPPR_CONFIG_ERR_BOUNDS) {
		return rc;
	}

	const uint16_t declared = rd_u16(&data[0]);
	const uint16_t table_space = rd_u16(&data[2]);

	if (declared > r->action_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	for (uint16_t i = 0; i < declared; i++) {
		const uint16_t pos = rd_u16(&data[REMAPPR_ACTION_TBL_HDR_LEN +
						  (uint32_t)i * REMAPPR_ACTION_TBL_REC_LEN]);

		if (pos >= table_space) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (r->action_positions != 0U && pos >= r->action_positions) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
	}
	return REMAPPR_CONFIG_OK;
}

/* The checks this build has: each one, and the decoder it runs, only where the
 * image has the table's reader (CONFIG_REMAPPR_CONFIG_CHECK_*). */
#define SHARED_TBL_KNOWN                                                       \
	(REMAPPR_SHARED_TBL_RADIO | REMAPPR_SHARED_TBL_MOUSE |                 \
	 REMAPPR_SHARED_TBL_ACTIONS)
#define SHARED_TBL_BUILT                                                       \
	((IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_RADIO) ? REMAPPR_SHARED_TBL_RADIO : 0U) | \
	 (IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_MOUSE) ? REMAPPR_SHARED_TBL_MOUSE : 0U) | \
	 (IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_ACTIONS) ? REMAPPR_SHARED_TBL_ACTIONS : 0U))

int remappr_config_check_shared(const uint8_t *buf, size_t len,
				const struct remappr_config_shared_rules *rules)
{
	const uint8_t tables = rules->tables;
	int rc = REMAPPR_CONFIG_OK;

	/* An image that reads a table whose check it built out is a build error:
	 * refuse every config rather than apply one unchecked (fail closed). */
	if ((tables & SHARED_TBL_KNOWN & ~SHARED_TBL_BUILT) != 0U) {
		return REMAPPR_CONFIG_ERR_CAPABILITY;
	}
	if (IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_RADIO) &&
	    (tables & REMAPPR_SHARED_TBL_RADIO)) {
		rc = check_radio(buf, len);
	}
	if (IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_MOUSE) && rc == REMAPPR_CONFIG_OK &&
	    (tables & REMAPPR_SHARED_TBL_MOUSE)) {
		rc = check_mouse(buf, len, rules->accel_points);
	}
	if (IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_ACTIONS) && rc == REMAPPR_CONFIG_OK &&
	    (tables & REMAPPR_SHARED_TBL_ACTIONS)) {
		rc = check_actions(buf, len, rules);
	}
	return rc;
}
