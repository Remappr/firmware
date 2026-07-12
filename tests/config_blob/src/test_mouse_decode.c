/*
 * MOUSE decode suite (§4b): TBL_MOUSE expands into a remappr_mouse_config
 * (cpi + auto-layer timeout + acceleration curve), an absent table leaves the
 * pointer on its built-in defaults, a header-only table carries no accel
 * points, and the final gate rejects an oversized curve or a truncated frame
 * (§21).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

ZTEST_SUITE(mouse_decode, NULL, NULL, NULL, NULL, NULL);

static struct remappr_mouse_accel_point accel_pool[8];

/* 2 accel points: (100 -> 1.00x), (400 -> 1.80x). Flat [speed, mult] pairs. */
static const uint16_t two_points[2 * 2] = {100, 100, 400, 180};

ZTEST(mouse_decode, test_decode_full)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_mouse(&b, 1600, 400, 0, two_points, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 1600);
	zassert_equal(cfg.auto_layer_timeout_ms, 400);
	zassert_equal(cfg.accel_point_count, 2);
	zassert_not_null(cfg.accel);
	zassert_equal(cfg.accel[0].speed_in, 100);
	zassert_equal(cfg.accel[0].mult_x100, 100);
	zassert_equal(cfg.accel[1].speed_in, 400);
	zassert_equal(cfg.accel[1].mult_x100, 180); /* 1.80x */
}

ZTEST(mouse_decode, test_absent_table_keeps_defaults)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	/* A blob with a LAYER table but no MOUSE table. */
	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 0, "absent table leaves cpi 0 (built-in default)");
	zassert_equal(cfg.accel_point_count, 0);
	zassert_is_null(cfg.accel);
}

ZTEST(mouse_decode, test_header_only_no_accel)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_mouse(&b, 800, 0, 0, NULL, 0);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 800);
	zassert_equal(cfg.accel_point_count, 0);
	zassert_is_null(cfg.accel, "no accel points -> NULL curve");
}

ZTEST(mouse_decode, test_accel_exceeds_pool)
{
	struct bb b;
	struct remappr_mouse_config cfg;
	static const uint16_t three[3 * 2] = {10, 100, 20, 120, 30, 140};

	bb_init(&b);
	bb_mouse(&b, 1000, 0, 0, three, 3);
	bb_finalize(&b, 2, 1, 1);

	/* Pool of only 2 points can't hold a 3-point curve. */
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool, 2,
						  &cfg),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(mouse_decode, test_truncated_points)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	/* Hand-build a table claiming 2 accel points but carrying only 1. */
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_MOUSE, 1);
	bb_put16(&b, 1600); /* cpi */
	bb_put16(&b, 0);    /* auto_layer_timeout_ms */
	bb_put8(&b, 2);     /* accel_point_count (lies) */
	bb_put8(&b, 0);     /* flags */
	bb_put16(&b, 100);  /* only one point: speed_in */
	bb_put16(&b, 100);  /*                 mult_x100 */
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}
