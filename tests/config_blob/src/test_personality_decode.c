/*
 * Personality decode suite (§29, Phase D): the optional TBL_PERSONALITY table
 * decodes into an enum remappr_personality. An absent table yields UNKNOWN, an
 * unrecognized value passes through verbatim (the role manager judges it), a
 * one-byte payload is sufficient (trailing reserved bytes are skipped), and the
 * codec rejects an unsupported table version or a zero-length frame.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <remappr/cluster_id.h>
#include <zephyr/ztest.h>

/* Build a minimal valid blob; @p p, when non-NULL, appends a personality table. */
static void build(struct bb *b, void (*p)(struct bb *))
{
	bb_init(b);
	if (p != NULL) {
		p(b);
	}
	bb_finalize(b, 1, 1, 1);
}

static void per_keyboard_full(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_put8(b, 0);   /* reserved0 */
	bb_put16(b, 0);  /* reserved1 */
	bb_table_end(b);
}

static void per_mouse_minimal(struct bb *b)
{
	/* Only the required first byte — exercises trailing-bytes-optional. */
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, REMAPPR_PERSONALITY_MOUSE_NODE);
	bb_table_end(b);
}

static void per_unknown_value(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, 99); /* not a known personality */
	bb_table_end(b);
}

static void per_bad_version(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 2); /* unsupported version */
	bb_put8(b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_table_end(b);
}

static void per_empty_frame(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	/* no payload bytes */
	bb_table_end(b);
}

static void per_role_coordinator(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_put8(b, REMAPPR_CFG_ROLE_VALID | REMAPPR_CFG_ROLE_COORD); /* role_flags */
	bb_put16(b, 0);
	bb_table_end(b);
}

static void per_role_follower(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_put8(b, REMAPPR_CFG_ROLE_VALID); /* role_flags: valid, coord clear */
	bb_table_end(b);
}

static void per_fwd_physical(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_put8(b, 0);                         /* role_flags: unset */
	bb_put8(b, REMAPPR_FWD_MODE_PHYSICAL); /* fwd_mode: mode A */
	bb_put8(b, 0);                         /* reserved */
	bb_table_end(b);
}

ZTEST(blob_personality, test_decode_present)
{
	struct bb b;
	enum remappr_personality p;

	build(&b, per_keyboard_full);
	zassert_equal(remappr_config_decode_personality(b.buf, b.len, &p),
		      REMAPPR_CONFIG_OK);
	zassert_equal(p, REMAPPR_PERSONALITY_KEYBOARD_NODE);
}

ZTEST(blob_personality, test_decode_one_byte_payload)
{
	struct bb b;
	enum remappr_personality p;

	build(&b, per_mouse_minimal);
	zassert_equal(remappr_config_decode_personality(b.buf, b.len, &p),
		      REMAPPR_CONFIG_OK);
	zassert_equal(p, REMAPPR_PERSONALITY_MOUSE_NODE);
}

ZTEST(blob_personality, test_table_optional)
{
	struct bb b;
	enum remappr_personality p;

	build(&b, NULL);
	zassert_equal(remappr_config_decode_personality(b.buf, b.len, &p),
		      REMAPPR_CONFIG_OK);
	zassert_equal(p, REMAPPR_PERSONALITY_UNKNOWN);
}

ZTEST(blob_personality, test_unknown_value_passthrough)
{
	struct bb b;
	enum remappr_personality p;

	build(&b, per_unknown_value);
	zassert_equal(remappr_config_decode_personality(b.buf, b.len, &p),
		      REMAPPR_CONFIG_OK);
	zassert_equal((int)p, 99);
}

ZTEST(blob_personality, test_bad_version_rejected)
{
	struct bb b;
	enum remappr_personality p;

	build(&b, per_bad_version);
	zassert_equal(remappr_config_decode_personality(b.buf, b.len, &p),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

ZTEST(blob_personality, test_empty_frame_rejected)
{
	struct bb b;
	enum remappr_personality p;

	build(&b, per_empty_frame);
	zassert_equal(remappr_config_decode_personality(b.buf, b.len, &p),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

/* ---- role_flags decode (§N4b, reused _reserved0 byte) -------------------- */

ZTEST(blob_personality, test_role_coordinator)
{
	struct bb b;
	uint8_t rf;

	build(&b, per_role_coordinator);
	zassert_equal(remappr_config_decode_role(b.buf, b.len, &rf),
		      REMAPPR_CONFIG_OK);
	zassert_true(rf & REMAPPR_CFG_ROLE_VALID, "role must be valid");
	zassert_true(rf & REMAPPR_CFG_ROLE_COORD, "coordinator bit set");
}

ZTEST(blob_personality, test_role_follower)
{
	struct bb b;
	uint8_t rf;

	build(&b, per_role_follower);
	zassert_equal(remappr_config_decode_role(b.buf, b.len, &rf),
		      REMAPPR_CONFIG_OK);
	zassert_true(rf & REMAPPR_CFG_ROLE_VALID, "role must be valid");
	zassert_false(rf & REMAPPR_CFG_ROLE_COORD, "coordinator bit clear");
}

/* Old-style table (reserved0 = 0) and a personality-only table both read as
 * unset, so the node keeps its Kconfig default role. */
ZTEST(blob_personality, test_role_unset_zero_reserved)
{
	struct bb b;
	uint8_t rf = 0xFF;

	build(&b, per_keyboard_full); /* emits reserved0 = 0 */
	zassert_equal(remappr_config_decode_role(b.buf, b.len, &rf),
		      REMAPPR_CONFIG_OK);
	zassert_false(rf & REMAPPR_CFG_ROLE_VALID, "zero reserved0 -> unset");
}

ZTEST(blob_personality, test_role_unset_short_table)
{
	struct bb b;
	uint8_t rf = 0xFF;

	build(&b, per_mouse_minimal); /* only the personality byte */
	zassert_equal(remappr_config_decode_role(b.buf, b.len, &rf),
		      REMAPPR_CONFIG_OK);
	zassert_equal(rf, 0U, "personality-only table carries no role");
}

ZTEST(blob_personality, test_role_unset_absent_table)
{
	struct bb b;
	uint8_t rf = 0xFF;

	build(&b, NULL);
	zassert_equal(remappr_config_decode_role(b.buf, b.len, &rf),
		      REMAPPR_CONFIG_OK);
	zassert_equal(rf, 0U, "absent table -> unset");
}

ZTEST(blob_personality, test_role_bad_version_rejected)
{
	struct bb b;
	uint8_t rf;

	build(&b, per_bad_version);
	zassert_equal(remappr_config_decode_role(b.buf, b.len, &rf),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* ---- fwd_mode decode (§N4c mode-A, reused _reserved1 low byte) ----------- */

ZTEST(blob_personality, test_fwd_mode_physical)
{
	struct bb b;
	uint8_t fm = 0xFF;

	build(&b, per_fwd_physical);
	zassert_equal(remappr_config_decode_fwd_mode(b.buf, b.len, &fm),
		      REMAPPR_CONFIG_OK);
	zassert_equal(fm, REMAPPR_FWD_MODE_PHYSICAL, "mode-A byte decoded");
}

/* A full table with a zero fwd_mode byte reads as mode B (the default). */
ZTEST(blob_personality, test_fwd_mode_zero_is_resolved)
{
	struct bb b;
	uint8_t fm = 0xFF;

	build(&b, per_keyboard_full); /* fwd_mode byte present and 0 */
	zassert_equal(remappr_config_decode_fwd_mode(b.buf, b.len, &fm),
		      REMAPPR_CONFIG_OK);
	zassert_equal(fm, REMAPPR_FWD_MODE_RESOLVED, "zero fwd byte -> mode B");
}

/* A role-only table (two bytes, no fwd_mode byte) defaults to mode B. */
ZTEST(blob_personality, test_fwd_mode_absent_short_table)
{
	struct bb b;
	uint8_t fm = 0xFF;

	build(&b, per_role_follower); /* personality + role_flags only */
	zassert_equal(remappr_config_decode_fwd_mode(b.buf, b.len, &fm),
		      REMAPPR_CONFIG_OK);
	zassert_equal(fm, REMAPPR_FWD_MODE_RESOLVED, "short table -> mode B");
}

ZTEST(blob_personality, test_fwd_mode_absent_table)
{
	struct bb b;
	uint8_t fm = 0xFF;

	build(&b, NULL);
	zassert_equal(remappr_config_decode_fwd_mode(b.buf, b.len, &fm),
		      REMAPPR_CONFIG_OK);
	zassert_equal(fm, REMAPPR_FWD_MODE_RESOLVED, "absent table -> mode B");
}

ZTEST(blob_personality, test_fwd_mode_bad_version_rejected)
{
	struct bb b;
	uint8_t fm;

	build(&b, per_bad_version);
	zassert_equal(remappr_config_decode_fwd_mode(b.buf, b.len, &fm),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* §5.4 cluster_mode, byte 3: ALONE decodes; the old reserved 0, a shorter
 * table and an absent table all read AUTO. */
static void per_cluster_alone(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_put8(b, 0);                          /* role_flags */
	bb_put8(b, REMAPPR_FWD_MODE_PHYSICAL);  /* fwd_mode */
	bb_put8(b, REMAPPR_CLUSTER_MODE_ALONE); /* cluster_mode */
	bb_table_end(b);
}

ZTEST(blob_personality, test_cluster_mode)
{
	struct bb b;
	uint8_t cm = 0xFF;
	uint8_t fm = 0xFF;

	build(&b, per_cluster_alone);
	zassert_ok(remappr_config_decode_cluster_mode(b.buf, b.len, &cm));
	zassert_equal(cm, REMAPPR_CLUSTER_MODE_ALONE);
	zassert_ok(remappr_config_decode_fwd_mode(b.buf, b.len, &fm));
	zassert_equal(fm, REMAPPR_FWD_MODE_PHYSICAL, "the byte before is still fwd_mode");

	build(&b, per_fwd_physical); /* reserved 0 in byte 3 */
	zassert_ok(remappr_config_decode_cluster_mode(b.buf, b.len, &cm));
	zassert_equal(cm, REMAPPR_CLUSTER_MODE_AUTO);
	build(&b, per_role_follower); /* two bytes */
	cm = 0xFF;
	zassert_ok(remappr_config_decode_cluster_mode(b.buf, b.len, &cm));
	zassert_equal(cm, REMAPPR_CLUSTER_MODE_AUTO);
	build(&b, NULL);
	cm = 0xFF;
	zassert_ok(remappr_config_decode_cluster_mode(b.buf, b.len, &cm));
	zassert_equal(cm, REMAPPR_CLUSTER_MODE_AUTO);
	build(&b, per_bad_version);
	zassert_equal(remappr_config_decode_cluster_mode(b.buf, b.len, &cm),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* §5.8 cluster_power, byte 4: OWN decodes; a four-byte table and an absent
 * table read AUTO. */
static void per_cluster_power_own(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_put8(b, 0);                          /* role_flags */
	bb_put8(b, 0);                          /* fwd_mode */
	bb_put8(b, REMAPPR_CLUSTER_MODE_ALONE); /* cluster_mode */
	bb_put8(b, REMAPPR_CLUSTER_POWER_OWN);  /* cluster_power */
	bb_table_end(b);
}

ZTEST(blob_personality, test_cluster_power)
{
	struct bb b;
	uint8_t cp = 0xFF;
	uint8_t cm = 0xFF;

	build(&b, per_cluster_power_own);
	zassert_ok(remappr_config_decode_cluster_power(b.buf, b.len, &cp));
	zassert_equal(cp, REMAPPR_CLUSTER_POWER_OWN);
	zassert_ok(remappr_config_decode_cluster_mode(b.buf, b.len, &cm));
	zassert_equal(cm, REMAPPR_CLUSTER_MODE_ALONE, "byte 3 is still cluster_mode");

	build(&b, per_cluster_alone); /* four bytes */
	zassert_ok(remappr_config_decode_cluster_power(b.buf, b.len, &cp));
	zassert_equal(cp, REMAPPR_CLUSTER_POWER_AUTO);
	build(&b, NULL);
	cp = 0xFF;
	zassert_ok(remappr_config_decode_cluster_power(b.buf, b.len, &cp));
	zassert_equal(cp, REMAPPR_CLUSTER_POWER_AUTO);
	build(&b, per_bad_version);
	zassert_equal(remappr_config_decode_cluster_power(b.buf, b.len, &cp),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

ZTEST_SUITE(blob_personality, NULL, NULL, NULL, NULL, NULL);
