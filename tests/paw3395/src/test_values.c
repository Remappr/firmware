/*
 * PAW3395 values: the §5.7.1 burst decode and what its readings mean, the
 * §8.2 resolution code and ripple threshold, the setup / run-time step lists
 * the driver runs, the §7.6 rest timings and the §7.5.1.1 aided calibration.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest assertions over pure decode/encode helpers and step builders

#include <remappr/paw3395_proto.h>
#include <zephyr/ztest.h>

static struct remappr_paw3395_cfg cfg_at(uint32_t cpi)
{
	return (struct remappr_paw3395_cfg){.cpi_x = cpi, .cpi_y = cpi};
}

/* ---- burst decode -------------------------------------------------------- */

ZTEST(paw3395_values, test_decode_moving_on_surface)
{
	const uint8_t b[REMAPPR_PAW3395_BURST_LEN] = {
		0x80, 0xB7, 0xFF, 0xFF, 0x02, 0x00, 0x40, 0x10, 0x7F, 0x03,
		0x0A, 0xBC,
	};
	struct remappr_paw3395_motion m;

	remappr_paw3395_decode(b, sizeof(b), &m);
	zassert_true(m.moved);
	zassert_false(m.lifted);
	zassert_equal(m.dx, -1);
	zassert_equal(m.dy, 2);
	zassert_equal(m.observation, 0xB7U);
	zassert_equal(m.squal, 0x40U);
	zassert_equal(m.rawdata_sum, 0x10U);
	zassert_equal(m.rawdata_max, 0x7FU);
	zassert_equal(m.rawdata_min, 0x03U);
	zassert_equal(m.shutter, 0x0ABCU); /* byte 10 is the upper nibble */
	zassert_equal(m.op_mode, 0U);
	zassert_false(m.has_squal2);
}

ZTEST(paw3395_values, test_decode_extremes_and_flags)
{
	const uint8_t b[REMAPPR_PAW3395_BURST_LEN] = {
		0x0A, 0x00, 0x00, 0x80, 0xFF, 0x7F, 0x00, 0x00, 0x00, 0x00,
		0xF1, 0x00,
	};
	struct remappr_paw3395_motion m;

	remappr_paw3395_decode(b, sizeof(b), &m);
	zassert_false(m.moved);
	zassert_true(m.lifted);
	zassert_equal(m.op_mode, 2U); /* rest2 */
	zassert_equal(m.dx, INT16_MIN);
	zassert_equal(m.dy, INT16_MAX);
	zassert_equal(m.shutter, 0x0100U); /* only 12 bits */
}

ZTEST(paw3395_values, test_decode_squal2_and_short_bursts)
{
	uint8_t b[REMAPPR_PAW3395_BURST_LEN_SQUAL2] = {0x80, 0, 3, 0, 4, 0, 0x50};
	struct remappr_paw3395_motion m;

	b[14] = 0x21U; /* §7.5.1.1: byte 14 is SQUAL2 */
	remappr_paw3395_decode(b, sizeof(b), &m);
	zassert_true(m.has_squal2);
	zassert_equal(m.squal2, 0x21U);
	zassert_equal(m.squal, 0x50U);

	/* Six bytes (deltas only): the rest reads 0. */
	remappr_paw3395_decode(b, 6U, &m);
	zassert_equal(m.dx, 3);
	zassert_equal(m.dy, 4);
	zassert_equal(m.squal, 0U);
	zassert_false(m.has_squal2);
}

ZTEST(paw3395_values, test_readings)
{
	/* §8.2: features = SQUAL x 4; max SQUAL 0xB6. */
	zassert_equal(remappr_paw3395_features(0x10U), 64U);
	zassert_equal(remappr_paw3395_features(REMAPPR_PAW3395_SQUAL_MAX), 728U);
	/* Average pixel = RawData_Sum x 1024 / 1296; the 0xA0 max -> 126. */
	zassert_equal(remappr_paw3395_avg_rawdata(REMAPPR_PAW3395_RAWDATA_SUM_MAX), 126U);
	zassert_equal(remappr_paw3395_avg_rawdata(0U), 0U);
	/* Chip_Observation: 0xB7 or 0xBF only. */
	zassert_true(remappr_paw3395_observation_ok(0xB7U));
	zassert_true(remappr_paw3395_observation_ok(0xBFU));
	zassert_false(remappr_paw3395_observation_ok(0x80U));
	zassert_false(remappr_paw3395_observation_ok(0xB6U));
	/* Tdly_obs: Rest3 period + 10 % (504 ms -> 555), 0 read as 1 (8 ms). */
	zassert_equal(remappr_paw3395_obs_delay_ms(0x3FU), 555U);
	zassert_equal(remappr_paw3395_obs_delay_ms(0U), 9U);
	zassert_equal(remappr_paw3395_obs_delay_ms(0xFFU), 2244U);
}

/* ---- resolution ---------------------------------------------------------- */

ZTEST(paw3395_values, test_cpi_clamp)
{
	zassert_equal(remappr_paw3395_cpi_clamp(0U), 50U);
	zassert_equal(remappr_paw3395_cpi_clamp(49U), 50U);
	zassert_equal(remappr_paw3395_cpi_clamp(50U), 50U);
	zassert_equal(remappr_paw3395_cpi_clamp(99U), 50U);
	zassert_equal(remappr_paw3395_cpi_clamp(1600U), 1600U);
	zassert_equal(remappr_paw3395_cpi_clamp(1625U), 1600U);
	zassert_equal(remappr_paw3395_cpi_clamp(26000U), 26000U);
	zassert_equal(remappr_paw3395_cpi_clamp(26049U), 26000U);
	zassert_equal(remappr_paw3395_cpi_clamp(UINT32_MAX), 26000U);
}

ZTEST(paw3395_values, test_res_code_matches_datasheet_points)
{
	/* §8.2: 0x0000 = 50, 0x0001 = 100, 0x0063 = 5000 (default),
	 * 0x018F = 20000, 0x0207 = 26000 (max). */
	zassert_equal(remappr_paw3395_res_code(50U), 0x0000U);
	zassert_equal(remappr_paw3395_res_code(100U), 0x0001U);
	zassert_equal(remappr_paw3395_res_code(5000U), 0x0063U);
	zassert_equal(remappr_paw3395_res_code(20000U), 0x018FU);
	zassert_equal(remappr_paw3395_res_code(26000U), 0x0207U);
	zassert_equal(remappr_paw3395_res_code(99999U), 0x0207U);
	zassert_equal(remappr_paw3395_res_cpi(0x0063U), 5000U);
	zassert_equal(remappr_paw3395_res_cpi(0x0207U), 26000U);
	zassert_equal(remappr_paw3395_res_cpi(0x0000U), 50U);
}

ZTEST(paw3395_values, test_cpi_steps)
{
	struct remappr_paw3395_step s[REMAPPR_PAW3395_CPI_STEPS];
	struct remappr_paw3395_cfg c = cfg_at(1600U);

	zassert_equal(remappr_paw3395_cpi_steps(&c, s, ARRAY_SIZE(s)), 6U);
	/* 1600 -> 31 = 0x001F on both axes, then SET_RESOLUTION. */
	zassert_equal(s[0].reg, REMAPPR_PAW3395_REG_RES_X_L);
	zassert_equal(s[0].val, 0x1FU);
	zassert_equal(s[1].reg, REMAPPR_PAW3395_REG_RES_X_H);
	zassert_equal(s[1].val, 0x00U);
	zassert_equal(s[2].reg, REMAPPR_PAW3395_REG_RES_Y_L);
	zassert_equal(s[2].val, 0x1FU);
	zassert_equal(s[3].reg, REMAPPR_PAW3395_REG_RES_Y_H);
	zassert_equal(s[4].reg, REMAPPR_PAW3395_REG_SET_RESOLUTION);
	zassert_equal(s[4].val, 0x01U);
	for (int i = 0; i < 5; i++) {
		zassert_equal(s[i].op, REMAPPR_PAW3395_OP_WRITE);
	}
	/* Below 9000: ripple off, other bits kept. */
	zassert_equal(s[5].op, REMAPPR_PAW3395_OP_SET_BITS);
	zassert_equal(s[5].reg, REMAPPR_PAW3395_REG_RIPPLE_CTRL);
	zassert_equal(s[5].mask, REMAPPR_PAW3395_RIPPLE_EN);
	zassert_equal(s[5].val, 0x00U);

	c = cfg_at(26000U);
	zassert_equal(remappr_paw3395_cpi_steps(&c, s, ARRAY_SIZE(s)), 6U);
	zassert_equal(s[0].val, 0x07U);
	zassert_equal(s[1].val, 0x02U);
	zassert_equal(s[5].val, REMAPPR_PAW3395_RIPPLE_EN);

	c = cfg_at(9000U);
	zassert_equal(remappr_paw3395_cpi_steps(&c, s, ARRAY_SIZE(s)), 6U);
	zassert_equal(s[5].val, REMAPPR_PAW3395_RIPPLE_EN);
	c = cfg_at(8950U);
	zassert_equal(remappr_paw3395_cpi_steps(&c, s, ARRAY_SIZE(s)), 6U);
	zassert_equal(s[5].val, 0x00U);

	zassert_equal(remappr_paw3395_cpi_steps(&c, s, 5U), 0U);
}

ZTEST(paw3395_values, test_cpi_steps_separate_axes)
{
	struct remappr_paw3395_step s[REMAPPR_PAW3395_CPI_STEPS];
	const struct remappr_paw3395_cfg c = {.cpi_x = 800U, .cpi_y = 12000U};

	zassert_equal(remappr_paw3395_cpi_steps(&c, s, ARRAY_SIZE(s)), 6U);
	zassert_equal(s[0].val, 15U);   /* 800 / 50 - 1 */
	zassert_equal(s[2].val, 0xEFU); /* 239 */
	zassert_equal(s[3].val, 0x00U);
	/* Ripple follows the faster axis. */
	zassert_equal(s[5].val, REMAPPR_PAW3395_RIPPLE_EN);
}

/* ---- single settings ------------------------------------------------------- */

ZTEST(paw3395_values, test_angle_tune_steps)
{
	struct remappr_paw3395_step s[4];
	struct remappr_paw3395_cfg c = {.angle_tune = -10};

	zassert_equal(remappr_paw3395_angle_tune_steps(&c, s, ARRAY_SIZE(s)), 4U);
	/* Bank 0x05: 0x77 the angle, 0x78 bit 7 the enable, back to bank 0. */
	zassert_equal(s[0].reg, REMAPPR_PAW3395_REG_BANK);
	zassert_equal(s[0].val, REMAPPR_PAW3395_BANK_ANGLE_TUNE);
	zassert_equal(s[1].reg, REMAPPR_PAW3395_REG_ANGLE_TUNE1);
	zassert_equal(s[1].val, 0xF6U); /* §8.2: 0xF6 = -10 degrees */
	zassert_equal(s[2].op, REMAPPR_PAW3395_OP_SET_BITS);
	zassert_equal(s[2].reg, REMAPPR_PAW3395_REG_ANGLE_TUNE2);
	zassert_equal(s[2].mask, REMAPPR_PAW3395_ANGLE_TUNE_EN);
	zassert_equal(s[2].val, REMAPPR_PAW3395_ANGLE_TUNE_EN);
	zassert_equal(s[3].reg, REMAPPR_PAW3395_REG_BANK);
	zassert_equal(s[3].val, 0x00U);

	c.angle_tune = 15;
	remappr_paw3395_angle_tune_steps(&c, s, ARRAY_SIZE(s));
	zassert_equal(s[1].val, 0x0FU);
	c.angle_tune = 90; /* clamped to +30 = 0x1E */
	remappr_paw3395_angle_tune_steps(&c, s, ARRAY_SIZE(s));
	zassert_equal(s[1].val, 0x1EU);
	c.angle_tune = -90; /* -30 = 0xE2 */
	remappr_paw3395_angle_tune_steps(&c, s, ARRAY_SIZE(s));
	zassert_equal(s[1].val, 0xE2U);
	c.angle_tune = 0;
	remappr_paw3395_angle_tune_steps(&c, s, ARRAY_SIZE(s));
	zassert_equal(s[1].val, 0x00U);
	zassert_equal(s[2].val, 0x00U, "0 degrees turns the tune off");
	zassert_equal(remappr_paw3395_angle_tune_steps(&c, s, 3U), 0U);
}

ZTEST(paw3395_values, test_axis_is_absolute)
{
	struct remappr_paw3395_step s[1];
	struct remappr_paw3395_cfg c = {0};

	/* No flips: the power-up orientation, INV_Y only. */
	zassert_equal(remappr_paw3395_axis_steps(&c, s, 1U), 1U);
	zassert_equal(s[0].op, REMAPPR_PAW3395_OP_SET_BITS);
	zassert_equal(s[0].reg, REMAPPR_PAW3395_REG_AXIS_CTRL);
	zassert_equal(s[0].mask, REMAPPR_PAW3395_AXIS_MASK);
	zassert_equal(s[0].val, 0x40U);

	c.invert_y = true;
	remappr_paw3395_axis_steps(&c, s, 1U);
	zassert_equal(s[0].val, 0x00U);
	c = (struct remappr_paw3395_cfg){.swap_xy = true, .invert_x = true};
	remappr_paw3395_axis_steps(&c, s, 1U);
	zassert_equal(s[0].val, 0xE0U);
}

ZTEST(paw3395_values, test_awake_motion_ctrl_and_snap)
{
	struct remappr_paw3395_step s[1];
	struct remappr_paw3395_cfg c = {0};

	remappr_paw3395_awake_steps(&c, s, 1U);
	zassert_equal(s[0].reg, REMAPPR_PAW3395_REG_PERFORMANCE);
	zassert_equal(s[0].mask, REMAPPR_PAW3395_PERF_AWAKE);
	zassert_equal(s[0].val, 0x00U, "rest modes on by default");
	c.force_awake = true;
	remappr_paw3395_awake_steps(&c, s, 1U);
	zassert_equal(s[0].val, REMAPPR_PAW3395_PERF_AWAKE);
	c = (struct remappr_paw3395_cfg){.mode = REMAPPR_PAW3395_MODE_CORDED_GAMING};
	remappr_paw3395_awake_steps(&c, s, 1U);
	zassert_equal(s[0].val, REMAPPR_PAW3395_PERF_AWAKE, "corded gaming keeps rest off");

	c = (struct remappr_paw3395_cfg){0};
	remappr_paw3395_motion_ctrl_steps(&c, s, 1U);
	zassert_equal(s[0].reg, REMAPPR_PAW3395_REG_MOTION_CTRL);
	zassert_equal(s[0].mask, REMAPPR_PAW3395_MOT_SET | REMAPPR_PAW3395_RES_MOD);
	zassert_equal(s[0].val, REMAPPR_PAW3395_RES_MOD);
	c.motion_active_high = true;
	remappr_paw3395_motion_ctrl_steps(&c, s, 1U);
	zassert_equal(s[0].val, REMAPPR_PAW3395_MOT_SET | REMAPPR_PAW3395_RES_MOD);

	c.angle_snap = true;
	remappr_paw3395_snap_steps(&c, s, 1U);
	zassert_equal(s[0].reg, REMAPPR_PAW3395_REG_ANGLE_SNAP);
	zassert_equal(s[0].mask, REMAPPR_PAW3395_ANGLE_SNAP_EN);
	zassert_equal(s[0].val, REMAPPR_PAW3395_ANGLE_SNAP_EN);
	zassert_equal(remappr_paw3395_snap_steps(&c, s, 0U), 0U);
}

ZTEST(paw3395_values, test_lift_steps)
{
	struct remappr_paw3395_step s[REMAPPR_PAW3395_SETUP_MAX];
	struct remappr_paw3395_cfg c = {.lift = REMAPPR_PAW3395_LIFT_2MM};
	size_t len;

	zassert_equal(remappr_paw3395_lift_steps(&c, s, ARRAY_SIZE(s)), 3U);
	zassert_equal(s[0].val, REMAPPR_PAW3395_BANK_LIFT);
	zassert_equal(s[1].reg, REMAPPR_PAW3395_REG_LIFT_CONFIG);
	zassert_equal(s[1].mask, REMAPPR_PAW3395_LIFT_HEIGHT);
	zassert_equal(s[1].val, REMAPPR_PAW3395_LIFT_CONFIG_2MM);
	zassert_equal(s[2].val, 0x00U);

	/* Calibrated: the §7.5.2 table. */
	c.lift = REMAPPR_PAW3395_LIFT_CALIBRATED;
	remappr_paw3395_seq_table(REMAPPR_PAW3395_SEQ_LIFT_CAL_ENABLE, &len);
	zassert_equal(remappr_paw3395_lift_steps(&c, s, ARRAY_SIZE(s)), len);
	zassert_equal(s[1].op, REMAPPR_PAW3395_OP_WRITE_VAR);

	/* A change leaves any calibration first (§7.5.3, 22 steps). */
	c.lift = REMAPPR_PAW3395_LIFT_1MM;
	zassert_equal(remappr_paw3395_lift_change_steps(&c, s, ARRAY_SIZE(s)), 22U + 3U);
	zassert_equal(s[1].val, 0x25U);
	zassert_equal(s[23].val, 0x00U, "1 mm");

	c.lift = REMAPPR_PAW3395_LIFT_COUNT;
	zassert_equal(remappr_paw3395_lift_steps(&c, s, ARRAY_SIZE(s)), 0U);
	zassert_equal(remappr_paw3395_lift_change_steps(&c, s, ARRAY_SIZE(s)), 0U);
}

/* ---- whole setups ------------------------------------------------------------ */

ZTEST(paw3395_values, test_setup_defaults)
{
	const struct remappr_paw3395_cfg cfg = cfg_at(1600U);
	struct remappr_paw3395_step s[REMAPPR_PAW3395_SETUP_MAX];
	size_t n = remappr_paw3395_setup_steps(&cfg, s, ARRAY_SIZE(s));
	size_t mode_len;
	size_t i = 0U;

	/* Clear latched motion: read 0x02..0x06 once (§6.1 step 7). */
	for (uint8_t reg = REMAPPR_PAW3395_REG_MOTION;
	     reg <= REMAPPR_PAW3395_REG_DELTA_Y_H; reg++, i++) {
		zassert_equal(s[i].op, REMAPPR_PAW3395_OP_READ);
		zassert_equal(s[i].reg, reg);
	}
	/* The high-performance table, written so a switch back is complete. */
	remappr_paw3395_mode_steps(REMAPPR_PAW3395_MODE_HIGH_PERFORMANCE, &mode_len);
	zassert_equal(s[i].val, 0x05U);
	i += mode_len;
	/* No rest timings; AWAKE clear; MOTION_CTRL. */
	zassert_equal(s[i].reg, REMAPPR_PAW3395_REG_PERFORMANCE);
	zassert_equal(s[i++].val, 0x00U);
	zassert_equal(s[i++].reg, REMAPPR_PAW3395_REG_MOTION_CTRL);
	/* Lift 1 mm, in bank 0x0C. */
	zassert_equal(s[i].reg, REMAPPR_PAW3395_REG_BANK);
	zassert_equal(s[i++].val, REMAPPR_PAW3395_BANK_LIFT);
	zassert_equal(s[i].reg, REMAPPR_PAW3395_REG_LIFT_CONFIG);
	zassert_equal(s[i++].val, 0x00U);
	zassert_equal(s[i++].val, 0x00U);
	/* Angle snap off, angle tune off, the power-up orientation. */
	zassert_equal(s[i].reg, REMAPPR_PAW3395_REG_ANGLE_SNAP);
	zassert_equal(s[i++].val, 0x00U);
	zassert_equal(s[i].val, REMAPPR_PAW3395_BANK_ANGLE_TUNE);
	i += 4U;
	zassert_equal(s[i].reg, REMAPPR_PAW3395_REG_AXIS_CTRL);
	zassert_equal(s[i++].val, REMAPPR_PAW3395_POWER_UP_AXIS);
	/* Resolution last. */
	zassert_equal(s[i].reg, REMAPPR_PAW3395_REG_RES_X_L);
	zassert_equal(n, i + REMAPPR_PAW3395_CPI_STEPS);
	/* Every step leaves bank 0 selected at the end. */
	zassert_equal(remappr_paw3395_config_steps(&cfg, s, ARRAY_SIZE(s)), n - 5U);
}

ZTEST(paw3395_values, test_setup_everything)
{
	const struct remappr_paw3395_cfg cfg = {
		.cpi_x = 12000U,
		.cpi_y = 12000U,
		.mode = REMAPPR_PAW3395_MODE_CORDED_GAMING,
		.lift = REMAPPR_PAW3395_LIFT_CALIBRATED,
		.angle_snap = true,
		.angle_tune = 15,
		.swap_xy = true,
		.invert_x = true,
		.motion_active_high = true,
		.rest = {.run_downshift_ms = 1000U, .rest1_period_ms = 2U,
			 .rest1_downshift_ms = 10000U, .rest2_period_ms = 100U,
			 .rest2_downshift_ms = 600000U, .rest3_period_ms = 504U},
	};
	struct remappr_paw3395_step s[REMAPPR_PAW3395_SETUP_MAX];
	size_t n = remappr_paw3395_setup_steps(&cfg, s, ARRAY_SIZE(s));
	size_t mode_len;
	size_t lift_len;

	remappr_paw3395_mode_steps(REMAPPR_PAW3395_MODE_CORDED_GAMING, &mode_len);
	remappr_paw3395_seq_table(REMAPPR_PAW3395_SEQ_LIFT_CAL_ENABLE, &lift_len);
	zassert_equal(n, 5U + mode_len + 9U + 1U + 1U + lift_len + 1U + 4U + 1U +
				 REMAPPR_PAW3395_CPI_STEPS);
	zassert_true(n <= REMAPPR_PAW3395_SETUP_MAX);

	size_t i = 5U + mode_len - 1U;

	zassert_equal(s[i++].val, 0x83U); /* the mode table */
	i += 9U;                           /* rest timings */
	zassert_equal(s[i++].val, REMAPPR_PAW3395_PERF_AWAKE);
	zassert_equal(s[i++].val, REMAPPR_PAW3395_MOT_SET | REMAPPR_PAW3395_RES_MOD);
	zassert_equal(s[i + 1U].op, REMAPPR_PAW3395_OP_WRITE_VAR); /* §7.5.2 */
	i += lift_len;
	zassert_equal(s[i++].val, REMAPPR_PAW3395_ANGLE_SNAP_EN);
	zassert_equal(s[i + 1U].val, 0x0FU); /* +15 degrees */
	i += 4U;
	zassert_equal(s[i++].val, 0x40U ^ (REMAPPR_PAW3395_AXIS_SWAP_XY |
					   REMAPPR_PAW3395_AXIS_INV_X));
	zassert_equal(s[n - 1U].val, REMAPPR_PAW3395_RIPPLE_EN); /* 12000 CPI */
}

ZTEST(paw3395_values, test_setup_refuses)
{
	struct remappr_paw3395_cfg cfg = cfg_at(800U);
	struct remappr_paw3395_step s[REMAPPR_PAW3395_SETUP_MAX];

	zassert_equal(remappr_paw3395_setup_steps(&cfg, s, 10U), 0U);
	zassert_equal(remappr_paw3395_config_steps(&cfg, s, 10U), 0U);
	cfg.mode = REMAPPR_PAW3395_MODE_COUNT;
	zassert_equal(remappr_paw3395_setup_steps(&cfg, s, ARRAY_SIZE(s)), 0U);
	cfg.mode = 0U;
	cfg.lift = REMAPPR_PAW3395_LIFT_COUNT;
	zassert_equal(remappr_paw3395_setup_steps(&cfg, s, ARRAY_SIZE(s)), 0U);
}

/* ---- rest timings (§7.6, §8.2) ------------------------------------------------ */

static const struct remappr_paw3395_step *find(const struct remappr_paw3395_step *s,
					       size_t n, uint8_t reg)
{
	for (size_t i = 0U; i < n; i++) {
		if (s[i].reg == reg) {
			return &s[i];
		}
	}
	return NULL;
}

ZTEST(paw3395_values, test_rest_steps_encode)
{
	struct remappr_paw3395_step s[16];
	struct remappr_paw3395_cfg c = {
		.rest = {.run_downshift_ms = 1000U, .rest1_period_ms = 1U,
			 .rest1_downshift_ms = 10000U, .rest2_period_ms = 100U,
			 .rest2_downshift_ms = 600000U, .rest3_period_ms = 504U},
	};
	size_t n = remappr_paw3395_rest_steps(&c, s, ARRAY_SIZE(s));

	zassert_equal(n, 9U);
	/* 1000 ms = 20000 x 50 us = 156 x 128 (RUN_M 6). */
	zassert_equal(find(s, n, REMAPPR_PAW3395_REG_RUN_DOWNSHIFT)->val, 156U);
	zassert_equal(find(s, n, REMAPPR_PAW3395_REG_RUN_DOWNSHIFT_MULT)->val, 6U);
	zassert_equal(find(s, n, REMAPPR_PAW3395_REG_RUN_DOWNSHIFT_MULT)->mask,
		      REMAPPR_PAW3395_RUN_M_MASK);
	zassert_equal(find(s, n, REMAPPR_PAW3395_REG_REST1_PERIOD)->val, 1U);
	/* 10000 ms at 1 ms = 156 x 64: the datasheet's own 0x9C. */
	zassert_equal(find(s, n, REMAPPR_PAW3395_REG_REST1_DOWNSHIFT)->val, 0x9CU);
	zassert_equal(find(s, n, REMAPPR_PAW3395_REG_REST2_PERIOD)->val, 0x19U);
	/* 600000 ms at 100 ms = 188 x 32 (REST2 multiplier 4, bits 6:4). */
	zassert_equal(find(s, n, REMAPPR_PAW3395_REG_REST2_DOWNSHIFT)->val, 188U);
	zassert_equal(find(s, n, REMAPPR_PAW3395_REG_REST3_PERIOD)->val, 0x3FU);

	/* The two multiplier writes to 0x7E touch their own bits only. */
	size_t mults = 0U;

	for (size_t i = 0U; i < n; i++) {
		if (s[i].reg != REMAPPR_PAW3395_REG_REST_DOWNSHIFT_MULT) {
			continue;
		}
		zassert_equal(s[i].op, REMAPPR_PAW3395_OP_SET_BITS);
		zassert_true(s[i].mask == REMAPPR_PAW3395_REST1_M_MASK ||
			     s[i].mask == REMAPPR_PAW3395_REST2_M_MASK);
		zassert_equal(s[i].val, s[i].mask == REMAPPR_PAW3395_REST1_M_MASK ? 5U : 0x40U);
		mults++;
	}
	zassert_equal(mults, 2U);
}

ZTEST(paw3395_values, test_rest_steps_only_what_is_set)
{
	struct remappr_paw3395_step s[16];
	struct remappr_paw3395_cfg c = {0};

	zassert_equal(remappr_paw3395_rest_steps(&c, s, ARRAY_SIZE(s)), 0U);
	/* Office leaves Rest1 at 10 ms: a downshift alone counts in it. */
	c.mode = REMAPPR_PAW3395_MODE_OFFICE;
	c.rest.rest1_downshift_ms = 9600U;
	zassert_equal(remappr_paw3395_rest_steps(&c, s, ARRAY_SIZE(s)), 2U);
	zassert_equal(s[0].reg, REMAPPR_PAW3395_REG_REST1_DOWNSHIFT);
	zassert_equal(s[0].val, 240U); /* 960 = 240 x 4 */
	zassert_equal(s[1].val, 1U);
	/* Out of range clamps; tiny values floor at 1. */
	c.rest = (struct remappr_paw3395_rest){.rest3_period_ms = 100000U,
					       .rest2_period_ms = 1U};
	zassert_equal(remappr_paw3395_rest_steps(&c, s, ARRAY_SIZE(s)), 2U);
	zassert_equal(find(s, 2U, REMAPPR_PAW3395_REG_REST3_PERIOD)->val, 255U);
	zassert_equal(find(s, 2U, REMAPPR_PAW3395_REG_REST2_PERIOD)->val, 1U);
	zassert_equal(remappr_paw3395_rest_steps(&c, s, 8U), 0U);
}

ZTEST(paw3395_values, test_rest_decode_datasheet_defaults)
{
	/* 0x77..0x7E after the power-up setting and high performance. */
	const uint8_t regs[REMAPPR_PAW3395_REST_REGS] = {
		0x4F, 0x01, 0x9C, 0x19, 0x5E, 0x3F, 0x07, 0x55,
	};
	struct remappr_paw3395_rest r;

	remappr_paw3395_rest_decode(regs, &r);
	zassert_equal(r.run_downshift_ms, 1011U);   /* 79 x 256 x 50 us   */
	zassert_equal(r.rest1_period_ms, 1U);
	zassert_equal(r.rest1_downshift_ms, 9984U); /* 156 x 64 x 1 ms    */
	zassert_equal(r.rest2_period_ms, 100U);
	zassert_equal(r.rest2_downshift_ms, 601600U); /* 94 x 64 x 100 ms */
	zassert_equal(r.rest3_period_ms, 504U);
}

ZTEST(paw3395_values, test_rest_round_trip)
{
	struct remappr_paw3395_cfg c = {
		.rest = {.run_downshift_ms = 250U, .rest1_period_ms = 3U,
			 .rest1_downshift_ms = 4000U, .rest2_period_ms = 200U,
			 .rest2_downshift_ms = 120000U, .rest3_period_ms = 800U},
	};
	struct remappr_paw3395_step s[16];
	size_t n = remappr_paw3395_rest_steps(&c, s, ARRAY_SIZE(s));
	uint8_t regs[REMAPPR_PAW3395_REST_REGS] = {0};

	for (size_t i = 0U; i < n; i++) {
		uint8_t *r = &regs[s[i].reg - REMAPPR_PAW3395_REG_RUN_DOWNSHIFT];

		*r = s[i].op == REMAPPR_PAW3395_OP_SET_BITS
			     ? (uint8_t)((*r & ~s[i].mask) | s[i].val)
			     : s[i].val;
	}
	struct remappr_paw3395_rest back;

	remappr_paw3395_rest_decode(regs, &back);
	/* Within 1 % of the ask (the chip's own tolerance is 10 %). */
	zassert_within(back.run_downshift_ms, 250U, 3U);
	zassert_equal(back.rest1_period_ms, 3U);
	zassert_within(back.rest1_downshift_ms, 4000U, 40U);
	zassert_equal(back.rest2_period_ms, 200U);
	zassert_within(back.rest2_downshift_ms, 120000U, 1200U);
	zassert_equal(back.rest3_period_ms, 800U);
}

/* ---- §7.5.1.1 aided calibration ------------------------------------------------ */

static void feed(struct remappr_paw3395_aid *aid, uint32_t n, uint8_t squal,
		 uint8_t rds, uint8_t squal2)
{
	const struct remappr_paw3395_motion m = {
		.moved = true, .squal = squal, .rawdata_sum = rds,
		.has_squal2 = true, .squal2 = squal2,
	};

	for (uint32_t i = 0U; i < n; i++) {
		remappr_paw3395_aid_add(aid, &m);
	}
}

ZTEST(paw3395_values, test_aid_detects_unique_surface)
{
	struct remappr_paw3395_aid aid = {0};
	struct remappr_paw3395_lift_cal cal = {0x33U, 0x0CU, 0x30U};

	/* Dark (avg < 48): threshold 23; ratio 20 < 23 and avg < 68. */
	feed(&aid, REMAPPR_PAW3395_AID_SAMPLES - 1U, 100U, 40U, 20U);
	zassert_false(remappr_paw3395_aid_ready(&aid));
	zassert_false(remappr_paw3395_aid_apply(&aid, &cal), "needs 3000");
	feed(&aid, 1U, 100U, 40U, 20U);
	zassert_true(remappr_paw3395_aid_ready(&aid));
	zassert_true(remappr_paw3395_aid_apply(&aid, &cal));
	zassert_equal(cal.a, 0x25U);
	zassert_equal(cal.b, 0x0CU);
	zassert_equal(cal.c, 0x2DU);
}

ZTEST(paw3395_values, test_aid_keeps_the_manual_result)
{
	struct remappr_paw3395_lift_cal cal = {0x33U, 0x0CU, 0x30U};
	struct remappr_paw3395_aid aid = {0};

	/* Bright (avg 50 >= 48): threshold 30; ratio 25 < 30 and 50 < 68. */
	feed(&aid, REMAPPR_PAW3395_AID_SAMPLES, 100U, 50U, 25U);
	zassert_true(remappr_paw3395_aid_apply(&aid, &cal));

	/* Ratio at the threshold: not unique. */
	cal = (struct remappr_paw3395_lift_cal){0x33U, 0x0CU, 0x30U};
	aid = (struct remappr_paw3395_aid){0};
	feed(&aid, REMAPPR_PAW3395_AID_SAMPLES, 100U, 40U, 23U);
	zassert_false(remappr_paw3395_aid_apply(&aid, &cal));
	zassert_equal(cal.a, 0x33U);

	/* Too bright for a unique surface. */
	aid = (struct remappr_paw3395_aid){0};
	feed(&aid, REMAPPR_PAW3395_AID_SAMPLES, 100U, 68U, 10U);
	zassert_false(remappr_paw3395_aid_apply(&aid, &cal));

	/* No features at all: no ratio, no division. */
	aid = (struct remappr_paw3395_aid){0};
	feed(&aid, REMAPPR_PAW3395_AID_SAMPLES, 0U, 10U, 0U);
	zassert_false(remappr_paw3395_aid_apply(&aid, &cal));
	zassert_equal(cal.a, 0x33U);
}

ZTEST(paw3395_values, test_aid_counts_only_moving_bursts_with_squal2)
{
	struct remappr_paw3395_aid aid = {0};
	struct remappr_paw3395_motion m = {.moved = true, .has_squal2 = true};

	remappr_paw3395_aid_add(&aid, &m);
	m.lifted = true;
	remappr_paw3395_aid_add(&aid, &m);
	m = (struct remappr_paw3395_motion){.has_squal2 = true};
	remappr_paw3395_aid_add(&aid, &m);
	m = (struct remappr_paw3395_motion){.moved = true};
	remappr_paw3395_aid_add(&aid, &m);
	zassert_equal(aid.samples, 1U);
}

ZTEST_SUITE(paw3395_values, NULL, NULL, NULL, NULL, NULL);
