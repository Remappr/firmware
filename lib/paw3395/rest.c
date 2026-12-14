// Pattern check: no GoF pattern (-) — rejected — rest-timing encode/decode is arithmetic over six register fields.
/*
 * PAW3395 rest modes (§7.6, §8.2 0x77..0x7E): milliseconds to registers and
 * back. Every timing is a count times a unit; downshifts also take a
 * power-of-two multiplier, chosen here as the smallest that fits the count in
 * a byte, which keeps the most resolution. All timings are ±10 % on the chip.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/paw3395_proto.h>

#define STEP(o, r, v, m) ((struct remappr_paw3395_step){.op = (o), .reg = (r), .val = (v), .mask = (m)})
#define W(r, v)          STEP(REMAPPR_PAW3395_OP_WRITE, (r), (v), 0U)
#define SET(r, m, v)     STEP(REMAPPR_PAW3395_OP_SET_BITS, (r), (v), (m))

#define REST_STEPS_MAX 9U
#define RUN_M_MAX      10U  /* 0x7D: 0 -> x2 .. 10 -> x2048        */
#define REST_M_MAX     7U   /* 0x7E: 0 -> x2 .. 7 -> x256 (each)    */
#define REST2_UNIT_MS  4U   /* slow clock (1 ms) x 4                */
#define REST3_UNIT_MS  8U   /* slow clock (1 ms) x 8                */
/* The longest a count can usefully be; larger asks clamp to 255 x max. */
#define MS_CAP         100000000U

/* Rest periods the power-up setting and §7.3 tables leave. */
#define REST1_PERIOD_MS        1U
#define REST1_PERIOD_OFFICE_MS 10U /* office writes 0x78 = 0x0A */
#define REST2_PERIOD_MS        100U /* 0x7A reset value 0x19 x 4 */

static uint32_t round_div(uint32_t num, uint32_t den)
{
	return (num + den / 2U) / den;
}

static uint8_t to_byte(uint32_t v)
{
	if (v < 1U) {
		return 1U; /* 0 is invalid or clipped to 1 (§8.2) */
	}
	return v > 255U ? 255U : (uint8_t)v;
}

/* count = value x 2^(m+1): the smallest m <= m_max whose value fits. */
static uint8_t scale(uint32_t count, uint8_t m_max, uint8_t *m_out)
{
	for (uint8_t m = 0U; m <= m_max; m++) {
		const uint32_t v = round_div(count, 2UL << m);

		if (v <= 255U) {
			*m_out = m;
			return to_byte(v);
		}
	}
	*m_out = m_max;
	return 255U;
}

static uint32_t cap_ms(uint32_t ms)
{
	return ms > MS_CAP ? MS_CAP : ms;
}

static uint32_t rest1_period(const struct remappr_paw3395_cfg *cfg)
{
	if (cfg->rest.rest1_period_ms != 0U) {
		return to_byte(cfg->rest.rest1_period_ms);
	}
	return cfg->mode == REMAPPR_PAW3395_MODE_OFFICE ? REST1_PERIOD_OFFICE_MS
							: REST1_PERIOD_MS;
}

static uint32_t rest2_period(const struct remappr_paw3395_cfg *cfg)
{
	if (cfg->rest.rest2_period_ms != 0U) {
		return to_byte(round_div(cap_ms(cfg->rest.rest2_period_ms), REST2_UNIT_MS)) *
		       REST2_UNIT_MS;
	}
	return REST2_PERIOD_MS;
}

/* A downshift: its count register, and its multiplier's bits in mult_reg. */
static size_t downshift(uint32_t count, uint8_t reg, uint8_t mult_reg,
			uint8_t mult_mask, struct remappr_paw3395_step *buf)
{
	const uint8_t m_max = mult_mask == REMAPPR_PAW3395_RUN_M_MASK ? RUN_M_MAX : REST_M_MAX;
	const uint8_t shift = mult_mask == REMAPPR_PAW3395_REST2_M_MASK ? 4U : 0U;
	uint8_t m;
	const uint8_t v = scale(count, m_max, &m);

	buf[0] = W(reg, v);
	buf[1] = SET(mult_reg, mult_mask, (uint8_t)(m << shift));
	return 2U;
}

static size_t periods(const struct remappr_paw3395_rest *r,
		      struct remappr_paw3395_step *buf)
{
	size_t n = 0U;

	if (r->rest1_period_ms != 0U) {
		buf[n++] = W(REMAPPR_PAW3395_REG_REST1_PERIOD, to_byte(cap_ms(r->rest1_period_ms)));
	}
	if (r->rest2_period_ms != 0U) {
		buf[n++] = W(REMAPPR_PAW3395_REG_REST2_PERIOD,
			     to_byte(round_div(cap_ms(r->rest2_period_ms), REST2_UNIT_MS)));
	}
	if (r->rest3_period_ms != 0U) {
		buf[n++] = W(REMAPPR_PAW3395_REG_REST3_PERIOD,
			     to_byte(round_div(cap_ms(r->rest3_period_ms), REST3_UNIT_MS)));
	}
	return n;
}

size_t remappr_paw3395_rest_steps(const struct remappr_paw3395_cfg *cfg,
				  struct remappr_paw3395_step *buf, size_t cap)
{
	const struct remappr_paw3395_rest *r = &cfg->rest;

	if (cap < REST_STEPS_MAX) {
		return 0U;
	}
	size_t n = periods(r, buf);

	/* Run downshift counts 50 us ticks: ms x 20. */
	if (r->run_downshift_ms != 0U) {
		n += downshift(cap_ms(r->run_downshift_ms) * 20U, REMAPPR_PAW3395_REG_RUN_DOWNSHIFT,
			       REMAPPR_PAW3395_REG_RUN_DOWNSHIFT_MULT,
			       REMAPPR_PAW3395_RUN_M_MASK, &buf[n]);
	}
	if (r->rest1_downshift_ms != 0U) {
		n += downshift(round_div(cap_ms(r->rest1_downshift_ms), rest1_period(cfg)),
			       REMAPPR_PAW3395_REG_REST1_DOWNSHIFT,
			       REMAPPR_PAW3395_REG_REST_DOWNSHIFT_MULT,
			       REMAPPR_PAW3395_REST1_M_MASK, &buf[n]);
	}
	if (r->rest2_downshift_ms != 0U) {
		n += downshift(round_div(cap_ms(r->rest2_downshift_ms), rest2_period(cfg)),
			       REMAPPR_PAW3395_REG_REST2_DOWNSHIFT,
			       REMAPPR_PAW3395_REG_REST_DOWNSHIFT_MULT,
			       REMAPPR_PAW3395_REST2_M_MASK, &buf[n]);
	}
	return n;
}

static uint32_t mult(uint8_t m, uint8_t m_max)
{
	return 2UL << (m > m_max ? m_max : m);
}

void remappr_paw3395_rest_decode(const uint8_t regs[REMAPPR_PAW3395_REST_REGS],
				 struct remappr_paw3395_rest *out)
{
	/* regs[i] is register 0x77 + i. */
	const uint32_t run_mult = mult(regs[6] & REMAPPR_PAW3395_RUN_M_MASK, RUN_M_MAX);
	const uint32_t rest1_mult = mult(regs[7] & REMAPPR_PAW3395_REST1_M_MASK, REST_M_MAX);
	const uint32_t rest2_mult = mult((regs[7] & REMAPPR_PAW3395_REST2_M_MASK) >> 4, REST_M_MAX);
	const uint32_t p1 = to_byte(regs[1]);
	const uint32_t p2 = (uint32_t)to_byte(regs[3]) * REST2_UNIT_MS;

	*out = (struct remappr_paw3395_rest){
		/* Downshift registers clip 0 to 1; periods treat 0 as invalid. */
		.run_downshift_ms = round_div((uint32_t)to_byte(regs[0]) * run_mult * 50U, 1000U),
		.rest1_period_ms = p1,
		.rest1_downshift_ms = (uint32_t)to_byte(regs[2]) * rest1_mult * p1,
		.rest2_period_ms = p2,
		.rest2_downshift_ms = (uint32_t)to_byte(regs[4]) * rest2_mult * p2,
		.rest3_period_ms = (uint32_t)to_byte(regs[5]) * REST3_UNIT_MS,
	};
}
