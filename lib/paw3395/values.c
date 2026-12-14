// Pattern check: Dispatch Map (Tier 0) — applied — config_steps walks a table of part builders (mode, rest, awake, ... resolution) in a fixed order.
/*
 * PAW3395 values: the §8.2 resolution code, the §5.7.1 motion burst and what
 * its readings mean, and the step lists that take a freshly powered-up sensor
 * to a board's settings or change one of them at run time.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <remappr/paw3395_proto.h>

#define STEP(o, r, v, m) ((struct remappr_paw3395_step){.op = (o), .reg = (r), .val = (v), .mask = (m)})
#define W(r, v)          STEP(REMAPPR_PAW3395_OP_WRITE, (r), (v), 0U)
#define SET(r, m, v)     STEP(REMAPPR_PAW3395_OP_SET_BITS, (r), (v), (m))

/* Worst case of each part config_steps writes. */
#define MODE_MAX       22U
#define REST_MAX       9U
#define LIFT_MAX       12U /* the §7.5.2 table */
#define TUNE_STEPS     4U
#define CONFIG_MAX                                                             \
	(MODE_MAX + REST_MAX + 1U + 1U + LIFT_MAX + 1U + TUNE_STEPS + 1U +     \
	 REMAPPR_PAW3395_CPI_STEPS)
#define CLEAR_STEPS    5U

_Static_assert(CLEAR_STEPS + CONFIG_MAX <= REMAPPR_PAW3395_SETUP_MAX,
	       "SETUP_MAX must hold the whole setup");
_Static_assert(22U + LIFT_MAX <= REMAPPR_PAW3395_SETUP_MAX,
	       "SETUP_MAX must hold a lift change (the §7.5.3 table first)");

/* ---- resolution ---------------------------------------------------------- */

uint16_t remappr_paw3395_cpi_clamp(uint32_t cpi)
{
	if (cpi < REMAPPR_PAW3395_CPI_MIN) {
		return REMAPPR_PAW3395_CPI_MIN;
	}
	if (cpi > REMAPPR_PAW3395_CPI_MAX) {
		return REMAPPR_PAW3395_CPI_MAX;
	}
	return (uint16_t)(cpi - cpi % REMAPPR_PAW3395_CPI_STEP);
}

uint16_t remappr_paw3395_res_code(uint32_t cpi)
{
	return (uint16_t)(remappr_paw3395_cpi_clamp(cpi) / REMAPPR_PAW3395_CPI_STEP - 1U);
}

uint32_t remappr_paw3395_res_cpi(uint16_t code)
{
	return ((uint32_t)code + 1U) * REMAPPR_PAW3395_CPI_STEP;
}

/* ---- the burst and its readings ------------------------------------------- */

void remappr_paw3395_decode(const uint8_t *burst, size_t len,
			    struct remappr_paw3395_motion *out)
{
	uint8_t b[REMAPPR_PAW3395_BURST_LEN_SQUAL2] = {0};

	memcpy(b, burst, len < sizeof(b) ? len : sizeof(b));
	*out = (struct remappr_paw3395_motion){
		.moved = (b[0] & REMAPPR_PAW3395_MOTION_MOT) != 0U,
		.lifted = (b[0] & REMAPPR_PAW3395_MOTION_LIFTED) != 0U,
		.op_mode = b[0] & REMAPPR_PAW3395_MOTION_OP_MODE,
		.observation = b[1],
		.dx = (int16_t)(uint16_t)(((uint16_t)b[3] << 8) | b[2]),
		.dy = (int16_t)(uint16_t)(((uint16_t)b[5] << 8) | b[4]),
		.squal = b[6],
		.rawdata_sum = b[7],
		.rawdata_max = b[8],
		.rawdata_min = b[9],
		/* Byte 10 is Shutter_Upper (bits 11:8), byte 11 Shutter_Lower. */
		.shutter = (uint16_t)(((uint16_t)(b[10] & REMAPPR_PAW3395_SHUTTER_UPPER_MASK)
				       << 8) | b[11]),
		.has_squal2 = len >= REMAPPR_PAW3395_BURST_LEN_SQUAL2,
		.squal2 = b[14],
	};
}

uint16_t remappr_paw3395_features(uint8_t squal)
{
	return (uint16_t)(squal * 4U);
}

uint8_t remappr_paw3395_avg_rawdata(uint8_t rawdata_sum)
{
	return (uint8_t)((uint32_t)rawdata_sum * 1024U / REMAPPR_PAW3395_FRAME_PIXELS);
}

bool remappr_paw3395_observation_ok(uint8_t val)
{
	return val == REMAPPR_PAW3395_OBSERVATION_OK_A ||
	       val == REMAPPR_PAW3395_OBSERVATION_OK_B;
}

uint32_t remappr_paw3395_obs_delay_ms(uint8_t rest3_period)
{
	const uint32_t frame_ms = (rest3_period != 0U ? rest3_period : 1U) * 8U;

	return (frame_ms * 11U + 9U) / 10U; /* + 10 %, rounded up */
}

/* ---- part builders -------------------------------------------------------- */

static size_t copy_steps(const struct remappr_paw3395_step *t, size_t len,
			 struct remappr_paw3395_step *buf, size_t cap)
{
	if (t == NULL || len > cap) {
		return 0U;
	}
	for (size_t i = 0U; i < len; i++) {
		buf[i] = t[i];
	}
	return len;
}

static size_t one_step(struct remappr_paw3395_step s,
		       struct remappr_paw3395_step *buf, size_t cap)
{
	if (cap < 1U) {
		return 0U;
	}
	buf[0] = s;
	return 1U;
}

size_t remappr_paw3395_cpi_steps(const struct remappr_paw3395_cfg *cfg,
				 struct remappr_paw3395_step *buf, size_t cap)
{
	if (cap < REMAPPR_PAW3395_CPI_STEPS) {
		return 0U;
	}
	const uint16_t x = remappr_paw3395_res_code(cfg->cpi_x);
	const uint16_t y = remappr_paw3395_res_code(cfg->cpi_y);
	const uint32_t top = cfg->cpi_x > cfg->cpi_y ? cfg->cpi_x : cfg->cpi_y;
	const bool ripple = remappr_paw3395_cpi_clamp(top) >= REMAPPR_PAW3395_RIPPLE_CPI;

	/* Low byte first, then high, then SET_RESOLUTION (§8.2). */
	buf[0] = W(REMAPPR_PAW3395_REG_RES_X_L, (uint8_t)(x & 0xFFU));
	buf[1] = W(REMAPPR_PAW3395_REG_RES_X_H, (uint8_t)(x >> 8));
	buf[2] = W(REMAPPR_PAW3395_REG_RES_Y_L, (uint8_t)(y & 0xFFU));
	buf[3] = W(REMAPPR_PAW3395_REG_RES_Y_H, (uint8_t)(y >> 8));
	buf[4] = W(REMAPPR_PAW3395_REG_SET_RESOLUTION, 0x01U);
	buf[5] = SET(REMAPPR_PAW3395_REG_RIPPLE_CTRL, REMAPPR_PAW3395_RIPPLE_EN,
		     ripple ? REMAPPR_PAW3395_RIPPLE_EN : 0U);
	return REMAPPR_PAW3395_CPI_STEPS;
}

/* The §7.3 table, high performance included, so a run-time switch back to
 * it is complete. */
static size_t mode_part(const struct remappr_paw3395_cfg *cfg,
			struct remappr_paw3395_step *buf, size_t cap)
{
	size_t len;
	const struct remappr_paw3395_step *t =
		remappr_paw3395_mode_steps((enum remappr_paw3395_mode)cfg->mode, &len);

	return copy_steps(t, len, buf, cap);
}

size_t remappr_paw3395_awake_steps(const struct remappr_paw3395_cfg *cfg,
				   struct remappr_paw3395_step *buf, size_t cap)
{
	const bool awake = !cfg->rest_hold &&
			   (cfg->force_awake || cfg->mode == REMAPPR_PAW3395_MODE_CORDED_GAMING);

	return one_step(SET(REMAPPR_PAW3395_REG_PERFORMANCE, REMAPPR_PAW3395_PERF_AWAKE,
			    awake ? REMAPPR_PAW3395_PERF_AWAKE : 0U),
			buf, cap);
}

size_t remappr_paw3395_motion_ctrl_steps(const struct remappr_paw3395_cfg *cfg,
					 struct remappr_paw3395_step *buf,
					 size_t cap)
{
	const uint8_t val = (uint8_t)((cfg->motion_active_high ? REMAPPR_PAW3395_MOT_SET : 0U) |
				      REMAPPR_PAW3395_RES_MOD);

	return one_step(SET(REMAPPR_PAW3395_REG_MOTION_CTRL,
			    REMAPPR_PAW3395_MOT_SET | REMAPPR_PAW3395_RES_MOD, val),
			buf, cap);
}

size_t remappr_paw3395_lift_steps(const struct remappr_paw3395_cfg *cfg,
				  struct remappr_paw3395_step *buf, size_t cap)
{
	size_t len;

	if (cfg->lift == REMAPPR_PAW3395_LIFT_CALIBRATED) {
		const struct remappr_paw3395_step *t =
			remappr_paw3395_seq_table(REMAPPR_PAW3395_SEQ_LIFT_CAL_ENABLE, &len);

		return copy_steps(t, len, buf, cap);
	}
	if (cfg->lift >= REMAPPR_PAW3395_LIFT_COUNT || cap < 3U) {
		return 0U;
	}
	buf[0] = W(REMAPPR_PAW3395_REG_BANK, REMAPPR_PAW3395_BANK_LIFT);
	buf[1] = SET(REMAPPR_PAW3395_REG_LIFT_CONFIG, REMAPPR_PAW3395_LIFT_HEIGHT,
		     cfg->lift == REMAPPR_PAW3395_LIFT_2MM ? REMAPPR_PAW3395_LIFT_CONFIG_2MM
							   : 0U);
	buf[2] = W(REMAPPR_PAW3395_REG_BANK, 0x00U);
	return 3U;
}

size_t remappr_paw3395_lift_change_steps(const struct remappr_paw3395_cfg *cfg,
					 struct remappr_paw3395_step *buf,
					 size_t cap)
{
	size_t len;
	const struct remappr_paw3395_step *t =
		remappr_paw3395_seq_table(REMAPPR_PAW3395_SEQ_LIFT_CAL_DISABLE, &len);
	const size_t n = copy_steps(t, len, buf, cap);
	const size_t k = n != 0U ? remappr_paw3395_lift_steps(cfg, &buf[n], cap - n) : 0U;

	return k != 0U ? n + k : 0U;
}

size_t remappr_paw3395_snap_steps(const struct remappr_paw3395_cfg *cfg,
				  struct remappr_paw3395_step *buf, size_t cap)
{
	return one_step(SET(REMAPPR_PAW3395_REG_ANGLE_SNAP, REMAPPR_PAW3395_ANGLE_SNAP_EN,
			    cfg->angle_snap ? REMAPPR_PAW3395_ANGLE_SNAP_EN : 0U),
			buf, cap);
}

size_t remappr_paw3395_angle_tune_steps(const struct remappr_paw3395_cfg *cfg,
					struct remappr_paw3395_step *buf,
					size_t cap)
{
	int deg = cfg->angle_tune;

	if (cap < TUNE_STEPS) {
		return 0U;
	}
	deg = deg > REMAPPR_PAW3395_ANGLE_TUNE_MAX ? REMAPPR_PAW3395_ANGLE_TUNE_MAX : deg;
	deg = deg < -REMAPPR_PAW3395_ANGLE_TUNE_MAX ? -REMAPPR_PAW3395_ANGLE_TUNE_MAX : deg;
	/* ANGLE[7:0] is signed degrees: 0xE2 = -30, 0x0F = +15 (§8.2). */
	buf[0] = W(REMAPPR_PAW3395_REG_BANK, REMAPPR_PAW3395_BANK_ANGLE_TUNE);
	buf[1] = W(REMAPPR_PAW3395_REG_ANGLE_TUNE1, (uint8_t)(int8_t)deg);
	buf[2] = SET(REMAPPR_PAW3395_REG_ANGLE_TUNE2, REMAPPR_PAW3395_ANGLE_TUNE_EN,
		     deg != 0 ? REMAPPR_PAW3395_ANGLE_TUNE_EN : 0U);
	buf[3] = W(REMAPPR_PAW3395_REG_BANK, 0x00U);
	return TUNE_STEPS;
}

size_t remappr_paw3395_axis_steps(const struct remappr_paw3395_cfg *cfg,
				  struct remappr_paw3395_step *buf, size_t cap)
{
	const uint8_t flips = (uint8_t)((cfg->swap_xy ? REMAPPR_PAW3395_AXIS_SWAP_XY : 0U) |
					(cfg->invert_x ? REMAPPR_PAW3395_AXIS_INV_X : 0U) |
					(cfg->invert_y ? REMAPPR_PAW3395_AXIS_INV_Y : 0U));

	return one_step(SET(REMAPPR_PAW3395_REG_AXIS_CTRL, REMAPPR_PAW3395_AXIS_MASK,
			    REMAPPR_PAW3395_POWER_UP_AXIS ^ flips),
			buf, cap);
}

/* ---- whole configurations -------------------------------------------------- */

/* In order: the mode table rewrites rest periods and Performance, so rest
 * timings and AWAKE follow it; the calibrated lift rewrites a bank 0x05
 * register some mode tables set, so it follows them too. */
static const remappr_paw3395_build_fn config_parts[] = {
	mode_part,
	remappr_paw3395_rest_steps,
	remappr_paw3395_awake_steps,
	remappr_paw3395_motion_ctrl_steps,
	remappr_paw3395_lift_steps,
	remappr_paw3395_snap_steps,
	remappr_paw3395_angle_tune_steps,
	remappr_paw3395_axis_steps,
	remappr_paw3395_cpi_steps,
};

static bool cfg_valid(const struct remappr_paw3395_cfg *cfg)
{
	return cfg->mode < REMAPPR_PAW3395_MODE_COUNT &&
	       cfg->lift < REMAPPR_PAW3395_LIFT_COUNT;
}

size_t remappr_paw3395_config_steps(const struct remappr_paw3395_cfg *cfg,
				    struct remappr_paw3395_step *buf, size_t cap)
{
	size_t n = 0U;

	if (cap < CONFIG_MAX || !cfg_valid(cfg)) {
		return 0U;
	}
	for (size_t i = 0U; i < sizeof(config_parts) / sizeof(config_parts[0]); i++) {
		n += config_parts[i](cfg, &buf[n], cap - n);
	}
	return n;
}

size_t remappr_paw3395_setup_steps(const struct remappr_paw3395_cfg *cfg,
				   struct remappr_paw3395_step *buf, size_t cap)
{
	if (cap < CLEAR_STEPS + CONFIG_MAX || !cfg_valid(cfg)) {
		return 0U;
	}
	/* Read 0x02..0x06 once to clear latched motion (§6.1 step 7). */
	size_t n = 0U;

	for (uint8_t reg = REMAPPR_PAW3395_REG_MOTION;
	     reg <= REMAPPR_PAW3395_REG_DELTA_Y_H; reg++) {
		buf[n++] = STEP(REMAPPR_PAW3395_OP_READ, reg, 0U, 0U);
	}
	return n + remappr_paw3395_config_steps(cfg, &buf[n], cap - n);
}
