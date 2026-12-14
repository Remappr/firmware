/*
 * PAW3395 sequencer and step tables: the §6.2 power-up setting as the
 * datasheet prints it, walked against a fake register file through every way
 * its 0x6C poll can end, plus the read-modify-write steps, the poll paces,
 * the datasheet's variables, the §7.3 modes and the §7.1 / §7.2 / §7.5
 * procedures.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest assertions over the pure sequencer with a fake register file

#include <remappr/paw3395_proto.h>
#include <zephyr/ztest.h>

/* ---- a fake sensor the sequencer talks to ------------------------------- */

#define LOG_MAX 256

struct run {
	uint8_t regs[256];      /* flat: banks are not modelled */
	uint8_t wr_reg[LOG_MAX];
	uint8_t wr_val[LOG_MAX];
	uint8_t vars[REMAPPR_PAW3395_VAR_COUNT];
	size_t writes;
	size_t reads;
	size_t poll_reads;
	int poll_hit;           /* poll_reg read (1-based) that answers; 0 never */
	uint8_t poll_reg;       /* 0: 0x6C                                  */
	uint8_t poll_val;       /* 0: 0x80                                  */
	uint32_t waited_us;
	size_t waits;
	size_t precise_waits;
	bool timed_out;
};

static uint8_t answer(struct run *r, uint8_t reg)
{
	const uint8_t poll_reg = r->poll_reg != 0U ? r->poll_reg : 0x6CU;
	const uint8_t hit = r->poll_val != 0U ? r->poll_val : 0x80U;

	r->reads++;
	if (reg != poll_reg) {
		return r->regs[reg];
	}
	r->poll_reads++;
	return (r->poll_hit != 0 && (int)r->poll_reads == r->poll_hit) ? hit : 0x00U;
}

static void walk(struct run *r, const struct remappr_paw3395_step *steps,
		 size_t len)
{
	struct remappr_paw3395_seq seq;
	struct remappr_paw3395_act act;
	uint8_t last = 0U;

	remappr_paw3395_seq_start(&seq, steps, len);
	remappr_paw3395_seq_vars(&seq, r->vars);
	for (int guard = 0; guard < 8192; guard++) {
		remappr_paw3395_seq_next(&seq, last, &act);
		if (act.kind == REMAPPR_PAW3395_ACT_DONE) {
			r->timed_out = remappr_paw3395_seq_timed_out(&seq);
			return;
		}
		if (act.kind == REMAPPR_PAW3395_ACT_WAIT) {
			r->waited_us += act.wait_us;
			r->waits++;
			r->precise_waits += act.precise;
			continue;
		}
		if (act.kind == REMAPPR_PAW3395_ACT_READ) {
			last = answer(r, act.reg);
			continue;
		}
		zassert_true(r->writes < LOG_MAX);
		r->wr_reg[r->writes] = act.reg;
		r->wr_val[r->writes] = act.val;
		r->writes++;
		r->regs[act.reg] = act.val;
	}
	zassert_unreachable("sequence never finished");
}

static size_t count_op(const struct remappr_paw3395_step *s, size_t len,
		       uint8_t op)
{
	size_t n = 0U;

	for (size_t i = 0U; i < len; i++) {
		n += s[i].op == op;
	}
	return n;
}

/* ---- §6.2 table, as printed ---------------------------------------------- */

ZTEST(paw3395_seq, test_power_up_table_shape)
{
	const struct remappr_paw3395_step *t = remappr_paw3395_power_up;
	const size_t n = remappr_paw3395_power_up_len;

	/* 137 writes, a wait, the poll, 3 fallback writes, 5 tail writes. */
	zassert_equal(n, 147U);
	zassert_equal(count_op(t, n, REMAPPR_PAW3395_OP_WRITE), 142U);
	zassert_equal(count_op(t, n, REMAPPR_PAW3395_OP_WRITE_ON_TIMEOUT), 3U);

	zassert_equal(t[137].op, REMAPPR_PAW3395_OP_DELAY_MS);
	zassert_equal(t[137].val, 1U);
	zassert_equal(t[138].op, REMAPPR_PAW3395_OP_POLL);
	zassert_equal(t[138].reg, 0x6CU);
	zassert_equal(t[138].val, 0x80U);

	/* Opens on bank 7, ends back on bank 0. */
	zassert_equal(t[0].reg, REMAPPR_PAW3395_REG_BANK);
	zassert_equal(t[0].val, 0x07U);
	zassert_equal(t[n - 1U].reg, REMAPPR_PAW3395_REG_BANK);
	zassert_equal(t[n - 1U].val, 0x00U);

	/* A reset inside the table would undo it. */
	for (size_t i = 0U; i < n; i++) {
		zassert_not_equal(t[i].reg, REMAPPR_PAW3395_REG_POWER_UP_RESET);
	}
}

ZTEST(paw3395_seq, test_power_up_table_matches_datasheet)
{
	const struct remappr_paw3395_step *t = remappr_paw3395_power_up;
	uint32_t sum = 0U;
	uint32_t k = 0U;

	/* Position-weighted sum of the 142 unconditional writes, from DS v0.8
	 * §6.2: any changed, dropped or swapped write moves it. */
	for (size_t i = 0U; i < remappr_paw3395_power_up_len; i++) {
		if (t[i].op != REMAPPR_PAW3395_OP_WRITE) {
			continue;
		}
		k++;
		sum += k * (((uint32_t)t[i].reg << 8) | t[i].val);
	}
	zassert_equal(sum, 0x0e582a59U, "sum 0x%08x", sum);

	/* Spots other drivers get wrong: steps 32-34 (bank 6) and step 98. */
	zassert_equal(t[31].reg, 0x6DU);
	zassert_equal(t[31].val, 0x70U);
	zassert_equal(t[32].reg, 0x6EU);
	zassert_equal(t[33].reg, 0x6FU);
	zassert_equal(t[33].val, 0x04U);
	zassert_equal(t[97].reg, 0x54U);
	zassert_equal(t[97].val, 0x5BU);

	/* The fallback, in order. */
	zassert_equal(t[139].reg, 0x7FU);
	zassert_equal(t[139].val, 0x14U);
	zassert_equal(t[140].reg, 0x6CU);
	zassert_equal(t[140].val, 0x00U);
	zassert_equal(t[141].reg, 0x7FU);
	zassert_equal(t[141].val, 0x00U);
}

/* ---- walking it ---------------------------------------------------------- */

ZTEST(paw3395_seq, test_poll_answers_at_once)
{
	static struct run r = {.poll_hit = 1};

	walk(&r, remappr_paw3395_power_up, remappr_paw3395_power_up_len);
	zassert_false(r.timed_out);
	zassert_equal(r.writes, 142U);
	zassert_equal(r.poll_reads, 1U);
	zassert_equal(r.waited_us, 1000U); /* only step 138 */
}

ZTEST(paw3395_seq, test_poll_answers_on_last_read)
{
	static struct run r = {.poll_hit = REMAPPR_PAW3395_POLL_MAX};

	walk(&r, remappr_paw3395_power_up, remappr_paw3395_power_up_len);
	zassert_false(r.timed_out);
	zassert_equal(r.writes, 142U);
	zassert_equal(r.poll_reads, REMAPPR_PAW3395_POLL_MAX);
	/* Step 138, then 1 ms between each of the 60 reads. */
	zassert_equal(r.waited_us, 1000U + (REMAPPR_PAW3395_POLL_MAX - 1U) * 1000U);
}

ZTEST(paw3395_seq, test_poll_never_answers_runs_fallback)
{
	static struct run r = {.poll_hit = 0};

	walk(&r, remappr_paw3395_power_up, remappr_paw3395_power_up_len);
	zassert_true(r.timed_out);
	zassert_equal(r.poll_reads, REMAPPR_PAW3395_POLL_MAX);
	zassert_equal(r.writes, 145U);
	/* Write 137 is the last before the poll; the fallback follows it. */
	zassert_equal(r.wr_reg[137], 0x7FU);
	zassert_equal(r.wr_val[137], 0x14U);
	zassert_equal(r.wr_reg[138], 0x6CU);
	zassert_equal(r.wr_val[138], 0x00U);
	zassert_equal(r.wr_reg[139], 0x7FU);
	zassert_equal(r.wr_val[139], 0x00U);
	zassert_equal(r.wr_reg[140], 0x22U); /* tail, step 140 */
}

ZTEST(paw3395_seq, test_done_stays_done)
{
	static const struct remappr_paw3395_step one[] = {
		{.op = REMAPPR_PAW3395_OP_WRITE, .reg = 0x40U, .val = 0x01U},
	};
	struct remappr_paw3395_seq seq;
	struct remappr_paw3395_act act;

	remappr_paw3395_seq_start(&seq, one, 1U);
	remappr_paw3395_seq_next(&seq, 0U, &act);
	zassert_equal(act.kind, REMAPPR_PAW3395_ACT_WRITE);
	remappr_paw3395_seq_next(&seq, 0U, &act);
	zassert_equal(act.kind, REMAPPR_PAW3395_ACT_DONE);
	remappr_paw3395_seq_next(&seq, 0U, &act);
	zassert_equal(act.kind, REMAPPR_PAW3395_ACT_DONE);
}

ZTEST(paw3395_seq, test_timeout_writes_skipped_after_a_hit)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_POLL, .reg = 0x6CU, .val = 0x80U},
		{.op = REMAPPR_PAW3395_OP_WRITE_ON_TIMEOUT, .reg = 0x10U, .val = 1U},
		{.op = REMAPPR_PAW3395_OP_WRITE, .reg = 0x11U, .val = 2U},
	};
	static struct run r = {.poll_hit = 3};

	walk(&r, t, ARRAY_SIZE(t));
	zassert_equal(r.writes, 1U);
	zassert_equal(r.wr_reg[0], 0x11U);
	zassert_equal(r.waits, 2U); /* between reads 1-2 and 2-3 */
}

/* ---- read-modify-write --------------------------------------------------- */

ZTEST(paw3395_seq, test_set_bits_keeps_the_rest)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_SET_BITS, .reg = 0x40U, .val = 0x02U,
		 .mask = 0x03U},
	};
	static struct run r;

	r.regs[0x40] = 0xA5U;
	walk(&r, t, ARRAY_SIZE(t));
	zassert_equal(r.reads, 1U);
	zassert_equal(r.writes, 1U);
	zassert_equal(r.wr_val[0], 0xA6U);
}

ZTEST(paw3395_seq, test_flip_bits)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_FLIP_BITS, .reg = 0x5BU, .val = 0x60U},
	};
	static struct run r;

	r.regs[0x5B] = 0x40U;
	walk(&r, t, ARRAY_SIZE(t));
	zassert_equal(r.wr_val[0], 0x20U);
}

ZTEST(paw3395_seq, test_read_only_reads)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_READ, .reg = 0x02U},
		{.op = REMAPPR_PAW3395_OP_READ, .reg = 0x03U},
	};
	static struct run r;

	walk(&r, t, ARRAY_SIZE(t));
	zassert_equal(r.reads, 2U);
	zassert_equal(r.writes, 0U);
}

/* ---- §7.3 modes ---------------------------------------------------------- */

ZTEST(paw3395_seq, test_mode_tables)
{
	size_t len;
	const struct remappr_paw3395_step *t;

	t = remappr_paw3395_mode_steps(REMAPPR_PAW3395_MODE_HIGH_PERFORMANCE, &len);
	zassert_not_null(t);
	zassert_equal(len, 22U);
	zassert_equal(t[21].op, REMAPPR_PAW3395_OP_SET_BITS);
	zassert_equal(t[21].reg, REMAPPR_PAW3395_REG_PERFORMANCE);
	zassert_equal(t[21].mask, REMAPPR_PAW3395_PERF_MODE);
	zassert_equal(t[21].val, 0U);

	t = remappr_paw3395_mode_steps(REMAPPR_PAW3395_MODE_LOW_POWER, &len);
	zassert_equal(len, 22U);
	zassert_equal(t[3].reg, 0x61U);
	zassert_equal(t[3].val, 0x3BU);
	zassert_equal(t[21].val, 1U);

	t = remappr_paw3395_mode_steps(REMAPPR_PAW3395_MODE_OFFICE, &len);
	zassert_equal(len, 22U);
	zassert_equal(t[1].val, 0x28U);
	zassert_equal(t[19].reg, 0x78U);
	zassert_equal(t[19].val, 0x0AU);
	zassert_equal(t[21].val, 2U);

	/* Corded gaming writes the whole Performance register at the end. */
	t = remappr_paw3395_mode_steps(REMAPPR_PAW3395_MODE_CORDED_GAMING, &len);
	zassert_equal(len, 20U);
	zassert_equal(t[19].op, REMAPPR_PAW3395_OP_WRITE);
	zassert_equal(t[19].reg, REMAPPR_PAW3395_REG_PERFORMANCE);
	zassert_equal(t[19].val, 0x83U);
	zassert_equal(t[6].val, 0x2FU);

	/* Every table ends on bank 0 before touching Performance. */
	for (int m = 0; m < REMAPPR_PAW3395_MODE_COUNT; m++) {
		t = remappr_paw3395_mode_steps(m, &len);
		zassert_equal(t[0].reg, REMAPPR_PAW3395_REG_BANK);
		zassert_equal(t[0].val, 0x05U);
	}

	zassert_is_null(remappr_paw3395_mode_steps(REMAPPR_PAW3395_MODE_COUNT, &len));
	zassert_equal(len, 0U);
}

/* ---- poll paces ----------------------------------------------------------- */

ZTEST(paw3395_seq, test_power_up_poll_waits_are_precise)
{
	static struct run r = {.poll_hit = 4};

	walk(&r, remappr_paw3395_power_up, remappr_paw3395_power_up_len);
	/* The step-138 wait is not held to ±1 %; the three between reads are. */
	zassert_equal(r.waits, 4U);
	zassert_equal(r.precise_waits, 3U);
}

ZTEST(paw3395_seq, test_masked_poll_compares_its_bits)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_POLL_LONG, .reg = 0x4CU, .val = 0x05U, .mask = 0x0FU},
	};
	static struct run r = {.poll_reg = 0x4CU, .poll_val = 0xA5U, .poll_hit = 2};

	walk(&r, t, ARRAY_SIZE(t));
	zassert_false(r.timed_out);
	zassert_equal(r.poll_reads, 2U);
	zassert_equal(r.precise_waits, 0U);
}

ZTEST(paw3395_seq, test_long_poll_gives_up_after_a_second)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_POLL_LONG, .reg = 0x02U, .val = 0x00U, .mask = 0x03U},
	};
	static struct run r;

	r.regs[0x02] = 0x03U; /* rest3, never run */
	walk(&r, t, ARRAY_SIZE(t));
	zassert_true(r.timed_out);
	zassert_equal(r.reads, REMAPPR_PAW3395_POLL_LONG_MAX);
	zassert_equal(r.waited_us, (REMAPPR_PAW3395_POLL_LONG_MAX - 1U) * 1000U);
}

ZTEST(paw3395_seq, test_spin_poll_never_waits)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_POLL_SPIN, .reg = 0x59U, .val = 0x80U, .mask = 0x80U},
	};
	static struct run r;

	walk(&r, t, ARRAY_SIZE(t));
	zassert_true(r.timed_out);
	zassert_equal(r.reads, REMAPPR_PAW3395_POLL_SPIN_MAX);
	zassert_equal(r.waits, 0U);

	static struct run hit = {.poll_reg = 0x59U, .poll_val = 0xC0U, .poll_hit = 7};

	walk(&hit, t, ARRAY_SIZE(t));
	zassert_false(hit.timed_out);
	zassert_equal(hit.poll_reads, 7U);
	zassert_equal(hit.waits, 0U);
}

ZTEST(paw3395_seq, test_a_timed_out_poll_stays_reported)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_POLL_SPIN, .reg = 0x10U, .val = 0x01U},
		{.op = REMAPPR_PAW3395_OP_POLL_SPIN, .reg = 0x11U, .val = 0x00U},
	};
	static struct run r;

	walk(&r, t, ARRAY_SIZE(t));
	zassert_true(r.timed_out, "the first poll failed though the second matched");
}

/* ---- variables ------------------------------------------------------------- */

ZTEST(paw3395_seq, test_variables_round_trip)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_READ_VAR, .reg = 0x40U, .mask = REMAPPR_PAW3395_VAR_MODE},
		{.op = REMAPPR_PAW3395_OP_LOAD_VAR, .val = 0x30U, .mask = REMAPPR_PAW3395_VAR_C},
		{.op = REMAPPR_PAW3395_OP_WRITE, .reg = 0x40U, .val = 0x80U},
		{.op = REMAPPR_PAW3395_OP_WRITE_VAR, .reg = 0x43U, .mask = REMAPPR_PAW3395_VAR_C},
		{.op = REMAPPR_PAW3395_OP_WRITE_VAR, .reg = 0x40U, .mask = REMAPPR_PAW3395_VAR_MODE},
		/* An unknown variable is skipped. */
		{.op = REMAPPR_PAW3395_OP_WRITE_VAR, .reg = 0x44U, .mask = REMAPPR_PAW3395_VAR_COUNT},
	};
	static struct run r;

	r.regs[0x40] = 0x02U;
	walk(&r, t, ARRAY_SIZE(t));
	zassert_equal(r.vars[REMAPPR_PAW3395_VAR_MODE], 0x02U);
	zassert_equal(r.vars[REMAPPR_PAW3395_VAR_C], 0x30U);
	zassert_equal(r.writes, 3U);
	zassert_equal(r.wr_reg[1], 0x43U);
	zassert_equal(r.wr_val[1], 0x30U);
	zassert_equal(r.wr_reg[2], 0x40U);
	zassert_equal(r.wr_val[2], 0x02U);
}

ZTEST(paw3395_seq, test_no_variables_skips_their_writes)
{
	static const struct remappr_paw3395_step t[] = {
		{.op = REMAPPR_PAW3395_OP_READ_VAR, .reg = 0x40U, .mask = REMAPPR_PAW3395_VAR_MODE},
		{.op = REMAPPR_PAW3395_OP_WRITE_VAR, .reg = 0x40U, .mask = REMAPPR_PAW3395_VAR_MODE},
		{.op = REMAPPR_PAW3395_OP_WRITE, .reg = 0x41U, .val = 0x01U},
	};
	struct remappr_paw3395_seq seq;
	struct remappr_paw3395_act act;

	remappr_paw3395_seq_start(&seq, t, ARRAY_SIZE(t));
	remappr_paw3395_seq_next(&seq, 0U, &act);
	zassert_equal(act.kind, REMAPPR_PAW3395_ACT_READ); /* still read */
	remappr_paw3395_seq_next(&seq, 0x55U, &act);
	zassert_equal(act.kind, REMAPPR_PAW3395_ACT_WRITE);
	zassert_equal(act.reg, 0x41U);
}

/* ---- §7 procedures, as printed ----------------------------------------------- */

struct wr {
	uint8_t reg;
	uint8_t val;
};

/* The writes a procedure makes, against a list typed from the datasheet. */
static void expect_writes(const struct run *r, const struct wr *want, size_t n)
{
	zassert_equal(r->writes, n, "%zu writes, want %zu", r->writes, n);
	for (size_t i = 0U; i < n; i++) {
		zassert_equal(r->wr_reg[i], want[i].reg, "write %zu: reg 0x%02x", i, r->wr_reg[i]);
		zassert_equal(r->wr_val[i], want[i].val, "write %zu: val 0x%02x", i, r->wr_val[i]);
	}
}

static const struct remappr_paw3395_step *table(enum remappr_paw3395_seq_id id,
						size_t *len)
{
	const struct remappr_paw3395_step *t = remappr_paw3395_seq_table(id, len);

	zassert_not_null(t);
	return t;
}

/* Walk one of the §7 tables. */
static void walk_seq(struct run *r, enum remappr_paw3395_seq_id id)
{
	size_t len;
	const struct remappr_paw3395_step *t = table(id, &len);

	walk(r, t, len);
}

ZTEST(paw3395_seq, test_seq_table_lookup)
{
	size_t len;

	zassert_equal(table(REMAPPR_PAW3395_SEQ_POWER_UP, &len), remappr_paw3395_power_up);
	zassert_equal(len, remappr_paw3395_power_up_len);
	for (int id = 0; id < REMAPPR_PAW3395_SEQ_COUNT; id++) {
		zassert_not_null(remappr_paw3395_seq_table(id, &len));
		zassert_true(len > 0U);
	}
	zassert_is_null(remappr_paw3395_seq_table(REMAPPR_PAW3395_SEQ_COUNT, &len));
	zassert_equal(len, 0U);
}

ZTEST(paw3395_seq, test_grab_as_printed)
{
	size_t len;
	const struct remappr_paw3395_step *t;
	static struct run r = {.poll_reg = 0x59U, .poll_val = 0xC0U, .poll_hit = 1};

	/* §7.1 steps 2-9: 0x02 polled to OP_Mode 0, 0x59 to PG_FIRST|PG_VALID. */
	r.regs[0x40] = 0x83U;
	r.regs[0x02] = 0x80U;
	r.regs[0x58] = 0x2AU;
	walk_seq(&r, REMAPPR_PAW3395_SEQ_GRAB_BEGIN);
	static const struct wr begin[] = {
		{0x7F, 0x00}, {0x40, 0x80}, {0x50, 0x01}, {0x55, 0x04}, {0x58, 0xFF},
	};
	expect_writes(&r, begin, ARRAY_SIZE(begin));
	zassert_false(r.timed_out);
	zassert_equal(r.vars[REMAPPR_PAW3395_VAR_MODE], 0x83U);
	t = table(REMAPPR_PAW3395_SEQ_GRAB_BEGIN, &len);
	zassert_equal(t[len - 1U].op, REMAPPR_PAW3395_OP_READ);
	zassert_equal(t[len - 1U].reg, 0x58U, "ends reading the first pixel");

	/* Steps 10-11. */
	t = table(REMAPPR_PAW3395_SEQ_GRAB_PIXEL, &len);
	zassert_equal(len, 2U);
	zassert_equal(t[0].op, REMAPPR_PAW3395_OP_POLL_SPIN);
	zassert_equal(t[0].reg, 0x59U);
	zassert_equal(t[0].mask, 0x80U);
	zassert_equal(t[1].reg, 0x58U);

	/* Steps 12-14, Performance put back from Var_Mode. */
	static struct run e;

	e.vars[REMAPPR_PAW3395_VAR_MODE] = 0x83U;
	walk_seq(&e, REMAPPR_PAW3395_SEQ_GRAB_END);
	static const struct wr end[] = {{0x40, 0x83}, {0x50, 0x00}, {0x55, 0x00}};

	expect_writes(&e, end, ARRAY_SIZE(end));
}

ZTEST(paw3395_seq, test_shutdown_as_printed)
{
	static struct run r;
	static const struct wr want[] = {{0x3B, 0xB6}};

	walk_seq(&r, REMAPPR_PAW3395_SEQ_SHUTDOWN);
	expect_writes(&r, want, ARRAY_SIZE(want));
}

ZTEST(paw3395_seq, test_lift_cal_start_as_printed)
{
	static struct run r;
	/* §7.5.1 step 3 a-q, b (the read) aside. */
	static const struct wr want[] = {
		{0x7F, 0x00}, {0x40, 0x80}, {0x7F, 0x05}, {0x43, 0xE7}, {0x7F, 0x04},
		{0x40, 0xC0}, {0x41, 0x10}, {0x44, 0x0C}, {0x45, 0x0C}, {0x46, 0x0C},
		{0x47, 0x0C}, {0x48, 0x0C}, {0x49, 0x0C}, {0x4A, 0x0C}, {0x4B, 0x0C},
		{0x40, 0xC1},
	};

	r.regs[0x40] = 0x01U;
	walk_seq(&r, REMAPPR_PAW3395_SEQ_LIFT_CAL_START);
	expect_writes(&r, want, ARRAY_SIZE(want));
	zassert_equal(r.vars[REMAPPR_PAW3395_VAR_MODE], 0x01U, "Var_Mode");
}

ZTEST(paw3395_seq, test_lift_cal_stop_polls_status)
{
	static struct run pass = {.poll_reg = 0x4CU, .poll_val = 0x35U, .poll_hit = 3};
	static struct run fail;
	static const struct wr want[] = {{0x40, 0x40}};

	walk_seq(&pass, REMAPPR_PAW3395_SEQ_LIFT_CAL_STOP);
	expect_writes(&pass, want, ARRAY_SIZE(want));
	zassert_false(pass.timed_out, "bits 3:0 = 5 passes");

	fail.regs[0x4C] = 0x04U;
	walk_seq(&fail, REMAPPR_PAW3395_SEQ_LIFT_CAL_STOP);
	zassert_true(fail.timed_out);
}

ZTEST(paw3395_seq, test_lift_cal_results_as_printed)
{
	static struct run failed;
	static struct run passed;
	static const struct wr want_failed[] = {
		{0x4E, 0x08}, {0x7F, 0x05}, {0x43, 0xE4}, {0x7F, 0x00}, {0x40, 0x01},
	};
	static const struct wr want_passed[] = {
		{0x7F, 0x0C}, {0x4E, 0x08}, {0x7F, 0x05}, {0x43, 0xE4}, {0x7F, 0x00},
		{0x40, 0x01},
	};

	failed.vars[REMAPPR_PAW3395_VAR_MODE] = 0x01U;
	walk_seq(&failed, REMAPPR_PAW3395_SEQ_LIFT_CAL_FAILED);
	expect_writes(&failed, want_failed, ARRAY_SIZE(want_failed));

	passed.vars[REMAPPR_PAW3395_VAR_MODE] = 0x01U;
	passed.regs[0x4D] = 0x33U;
	walk_seq(&passed, REMAPPR_PAW3395_SEQ_LIFT_CAL_PASSED);
	expect_writes(&passed, want_passed, ARRAY_SIZE(want_passed));
	zassert_equal(passed.vars[REMAPPR_PAW3395_VAR_A], 0x33U, "VarA = 0x4D");
	zassert_equal(passed.vars[REMAPPR_PAW3395_VAR_B], 0x0CU);
	zassert_equal(passed.vars[REMAPPR_PAW3395_VAR_C], 0x30U);
}

ZTEST(paw3395_seq, test_lift_cal_enable_as_printed)
{
	static struct run r;
	/* §7.5.2 1-12 with VarA 0x33, VarB 0x0C, VarC 0x30. */
	static const struct wr want[] = {
		{0x7F, 0x0C}, {0x41, 0x33}, {0x43, 0x30}, {0x44, 0x0C}, {0x4E, 0x08},
		{0x5A, 0x0D}, {0x5B, 0x05}, {0x7F, 0x05}, {0x6E, 0x0F}, {0x7F, 0x09},
		{0x71, 0x0C}, {0x7F, 0x00},
	};

	r.vars[REMAPPR_PAW3395_VAR_A] = 0x33U;
	r.vars[REMAPPR_PAW3395_VAR_B] = 0x0CU;
	r.vars[REMAPPR_PAW3395_VAR_C] = 0x30U;
	walk_seq(&r, REMAPPR_PAW3395_SEQ_LIFT_CAL_ENABLE);
	expect_writes(&r, want, ARRAY_SIZE(want));
}

ZTEST(paw3395_seq, test_lift_cal_disable_as_printed)
{
	static struct run r;
	/* §7.5.3 1-22. */
	static const struct wr want[] = {
		{0x7F, 0x0C}, {0x41, 0x25}, {0x43, 0x2D}, {0x44, 0x0C}, {0x4A, 0x10},
		{0x4B, 0x0C}, {0x4C, 0x40}, {0x4E, 0x08}, {0x53, 0x16}, {0x54, 0x1A},
		{0x55, 0x18}, {0x56, 0x14}, {0x5A, 0x0D}, {0x5B, 0x05}, {0x5F, 0x1E},
		{0x66, 0x30}, {0x7F, 0x05}, {0x6E, 0x0F}, {0x7F, 0x09}, {0x71, 0x0C},
		{0x72, 0x07}, {0x7F, 0x00},
	};

	walk_seq(&r, REMAPPR_PAW3395_SEQ_LIFT_CAL_DISABLE);
	expect_writes(&r, want, ARRAY_SIZE(want));
}

ZTEST_SUITE(paw3395_seq, NULL, NULL, NULL, NULL, NULL);
