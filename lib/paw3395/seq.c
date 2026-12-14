// Pattern check: Dispatch Map (Tier 0) — applied — step op -> handler table; each handler turns one step into the driver's next action.
/*
 * PAW3395 sequencer: walks a step table and hands the driver one bus action
 * at a time (write, read, wait), taking each read back on the next call. Pure
 * state, no clock and no bus, so every datasheet sequence runs on native_sim.
 * Polls come in three paces (the §6.2 one at a precise 1 ms, "continuously
 * read" at 1 ms, back to back); a few procedures keep values in the
 * datasheet's named variables (Var_Mode, VarA..VarC), held by the caller.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/paw3395_proto.h>

/* Where a step that needs more than one action stands. */
enum {
	PHASE_START = 0,
	PHASE_READ_SENT, /* a READ went out; read_val is its answer */
	PHASE_WAITED,    /* a poll's wait went out                  */
};

/* How a poll op paces its reads. */
struct poll_pace {
	uint32_t every_us; /* 0: back to back */
	uint16_t max;
	bool precise;
};

static const struct poll_pace pace_power_up = {
	REMAPPR_PAW3395_POLL_EVERY_MS * 1000U, REMAPPR_PAW3395_POLL_MAX, true};
static const struct poll_pace pace_long = {
	REMAPPR_PAW3395_POLL_EVERY_MS * 1000U, REMAPPR_PAW3395_POLL_LONG_MAX, false};
static const struct poll_pace pace_spin = {0U, REMAPPR_PAW3395_POLL_SPIN_MAX, false};

static void emit(struct remappr_paw3395_act *out, uint8_t kind, uint8_t reg,
		 uint8_t val, uint32_t wait_us)
{
	out->kind = kind;
	out->reg = reg;
	out->val = val;
	out->precise = false;
	out->wait_us = wait_us;
}

static void step_done(struct remappr_paw3395_seq *seq)
{
	seq->pos++;
	seq->phase = PHASE_START;
}

static uint8_t *var_of(struct remappr_paw3395_seq *seq,
		       const struct remappr_paw3395_step *s)
{
	if (seq->vars == NULL || s->mask >= REMAPPR_PAW3395_VAR_COUNT) {
		return NULL;
	}
	return &seq->vars[s->mask];
}

/* A handler returns true when it produced an action; false moves on to the
 * next step without one. */
typedef bool (*step_fn)(struct remappr_paw3395_seq *seq,
			const struct remappr_paw3395_step *s, uint8_t read_val,
			struct remappr_paw3395_act *out);

static bool do_write(struct remappr_paw3395_seq *seq,
		     const struct remappr_paw3395_step *s, uint8_t read_val,
		     struct remappr_paw3395_act *out)
{
	(void)read_val;
	emit(out, REMAPPR_PAW3395_ACT_WRITE, s->reg, s->val, 0U);
	step_done(seq);
	return true;
}

static bool do_delay(struct remappr_paw3395_seq *seq,
		     const struct remappr_paw3395_step *s, uint8_t read_val,
		     struct remappr_paw3395_act *out)
{
	(void)read_val;
	emit(out, REMAPPR_PAW3395_ACT_WAIT, 0U, 0U, (uint32_t)s->val * 1000U);
	step_done(seq);
	return true;
}

static bool do_write_on_timeout(struct remappr_paw3395_seq *seq,
				const struct remappr_paw3395_step *s,
				uint8_t read_val, struct remappr_paw3395_act *out)
{
	if (!seq->timed_out) {
		step_done(seq);
		return false;
	}
	return do_write(seq, s, read_val, out);
}

/* READ drops the value (the driver still holds it); READ_VAR keeps it. */
static bool do_read(struct remappr_paw3395_seq *seq,
		    const struct remappr_paw3395_step *s, uint8_t read_val,
		    struct remappr_paw3395_act *out)
{
	if (seq->phase != PHASE_READ_SENT) {
		emit(out, REMAPPR_PAW3395_ACT_READ, s->reg, 0U, 0U);
		seq->phase = PHASE_READ_SENT;
		return true;
	}
	uint8_t *var = (s->op == REMAPPR_PAW3395_OP_READ_VAR) ? var_of(seq, s) : NULL;

	if (var != NULL) {
		*var = read_val;
	}
	step_done(seq);
	return false;
}

static bool do_write_var(struct remappr_paw3395_seq *seq,
			 const struct remappr_paw3395_step *s, uint8_t read_val,
			 struct remappr_paw3395_act *out)
{
	const uint8_t *var = var_of(seq, s);

	(void)read_val;
	step_done(seq);
	if (var == NULL) {
		return false; /* no variables given: the step is skipped */
	}
	emit(out, REMAPPR_PAW3395_ACT_WRITE, s->reg, *var, 0U);
	return true;
}

static bool do_load_var(struct remappr_paw3395_seq *seq,
			const struct remappr_paw3395_step *s, uint8_t read_val,
			struct remappr_paw3395_act *out)
{
	uint8_t *var = var_of(seq, s);

	(void)read_val;
	(void)out;
	if (var != NULL) {
		*var = s->val;
	}
	step_done(seq);
	return false;
}

/* Read, then write back with some bits replaced (SET_BITS) or flipped. */
static bool do_modify(struct remappr_paw3395_seq *seq,
		      const struct remappr_paw3395_step *s, uint8_t read_val,
		      struct remappr_paw3395_act *out)
{
	if (seq->phase != PHASE_READ_SENT) {
		emit(out, REMAPPR_PAW3395_ACT_READ, s->reg, 0U, 0U);
		seq->phase = PHASE_READ_SENT;
		return true;
	}
	uint8_t val = (s->op == REMAPPR_PAW3395_OP_FLIP_BITS)
			      ? (uint8_t)(read_val ^ s->val)
			      : (uint8_t)((read_val & ~s->mask) | (s->val & s->mask));

	emit(out, REMAPPR_PAW3395_ACT_WRITE, s->reg, val, 0U);
	step_done(seq);
	return true;
}

static const struct poll_pace *pace_of(uint8_t op)
{
	if (op == REMAPPR_PAW3395_OP_POLL_LONG) {
		return &pace_long;
	}
	return op == REMAPPR_PAW3395_OP_POLL_SPIN ? &pace_spin : &pace_power_up;
}

static bool poll_matches(const struct remappr_paw3395_step *s, uint8_t read_val)
{
	const uint8_t mask = s->mask != 0U ? s->mask : 0xFFU;

	return (read_val & mask) == s->val;
}

/* After an unmatched read: the next read, now or after the pace's wait. */
static bool poll_again(struct remappr_paw3395_seq *seq,
		       const struct remappr_paw3395_step *s,
		       const struct poll_pace *pace, struct remappr_paw3395_act *out)
{
	if (pace->every_us == 0U) {
		emit(out, REMAPPR_PAW3395_ACT_READ, s->reg, 0U, 0U);
		return true; /* still PHASE_READ_SENT */
	}
	emit(out, REMAPPR_PAW3395_ACT_WAIT, 0U, 0U, pace->every_us);
	out->precise = pace->precise;
	seq->phase = PHASE_WAITED;
	return true;
}

static bool do_poll(struct remappr_paw3395_seq *seq,
		    const struct remappr_paw3395_step *s, uint8_t read_val,
		    struct remappr_paw3395_act *out)
{
	const struct poll_pace *pace = pace_of(s->op);

	if (seq->phase == PHASE_START) {
		seq->polls = 0U;
		seq->timed_out = false;
	}
	if (seq->phase != PHASE_READ_SENT) {
		emit(out, REMAPPR_PAW3395_ACT_READ, s->reg, 0U, 0U);
		seq->phase = PHASE_READ_SENT;
		return true;
	}
	seq->polls++;
	if (poll_matches(s, read_val)) {
		step_done(seq);
		return false;
	}
	if (seq->polls >= pace->max) {
		seq->timed_out = true;
		seq->any_timed_out = true;
		step_done(seq);
		return false;
	}
	return poll_again(seq, s, pace, out);
}

static const step_fn handlers[] = {
	[REMAPPR_PAW3395_OP_WRITE] = do_write,
	[REMAPPR_PAW3395_OP_DELAY_MS] = do_delay,
	[REMAPPR_PAW3395_OP_POLL] = do_poll,
	[REMAPPR_PAW3395_OP_WRITE_ON_TIMEOUT] = do_write_on_timeout,
	[REMAPPR_PAW3395_OP_SET_BITS] = do_modify,
	[REMAPPR_PAW3395_OP_FLIP_BITS] = do_modify,
	[REMAPPR_PAW3395_OP_READ] = do_read,
	[REMAPPR_PAW3395_OP_POLL_LONG] = do_poll,
	[REMAPPR_PAW3395_OP_POLL_SPIN] = do_poll,
	[REMAPPR_PAW3395_OP_READ_VAR] = do_read,
	[REMAPPR_PAW3395_OP_WRITE_VAR] = do_write_var,
	[REMAPPR_PAW3395_OP_LOAD_VAR] = do_load_var,
};

void remappr_paw3395_seq_start(struct remappr_paw3395_seq *seq,
			       const struct remappr_paw3395_step *steps,
			       size_t len)
{
	*seq = (struct remappr_paw3395_seq){.steps = steps, .len = len};
}

void remappr_paw3395_seq_vars(struct remappr_paw3395_seq *seq, uint8_t *vars)
{
	seq->vars = vars;
}

void remappr_paw3395_seq_next(struct remappr_paw3395_seq *seq,
			      uint8_t read_val,
			      struct remappr_paw3395_act *out)
{
	while (seq->pos < seq->len) {
		const struct remappr_paw3395_step *s = &seq->steps[seq->pos];
		step_fn fn = (s->op < sizeof(handlers) / sizeof(handlers[0]))
				     ? handlers[s->op]
				     : NULL;

		if (fn == NULL) {
			step_done(seq); /* an unknown op is skipped, never hangs */
			continue;
		}
		if (fn(seq, s, read_val, out)) {
			return;
		}
	}
	emit(out, REMAPPR_PAW3395_ACT_DONE, 0U, 0U, 0U);
}

bool remappr_paw3395_seq_timed_out(const struct remappr_paw3395_seq *seq)
{
	return seq->any_timed_out;
}
