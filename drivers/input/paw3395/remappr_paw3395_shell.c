// Pattern check: Dispatch Map (Tier 0) — applied — the shell's subcommand table maps each command to one <remappr/paw3395.h> call.
/*
 * "paw3395 ..." bench shell over the PAW3395 driver's run-time interface
 * (<remappr/paw3395.h>): every setting and procedure of the datasheet, from a
 * serial console. Talks to the first pixart,paw3395 node.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include <remappr/paw3395.h>

static const struct device *const paw =
	DEVICE_DT_GET(DT_COMPAT_GET_ANY_STATUS_OKAY(pixart_paw3395));

/* The last calibration's result, for "liftcal aid" and "liftcal apply". */
static struct remappr_paw3395_lift_cal found = {0x25, 0x0C, 0x2D};
static bool have_found;
static uint8_t frame[REMAPPR_PAW3395_FRAME_PIXELS];

static const char *const mode_names[] = {"hp", "lp", "office", "corded"};
static const char *const lift_names[] = {"1", "2", "cal"};
static const char *const op_modes[] = {"run", "rest1", "rest2", "rest3"};

static int done(const struct shell *sh, int err)
{
	if (err != 0) {
		shell_error(sh, "failed (%d)", err);
	}
	return err;
}

static int parse_long(const struct shell *sh, const char *s, long min, long max,
		      long *out)
{
	int err = 0;
	long v = shell_strtol(s, 0, &err);

	if (err != 0 || v < min || v > max) {
		shell_error(sh, "%s: want %ld..%ld", s, min, max);
		return -EINVAL;
	}
	*out = v;
	return 0;
}

static int parse_bool(const struct shell *sh, const char *s, bool *out)
{
	int err = 0;

	*out = shell_strtobool(s, 0, &err);
	if (err != 0) {
		shell_error(sh, "%s: want on or off", s);
	}
	return err;
}

/* Index of @p s in @p names, or -1. */
static int lookup(const char *const *names, size_t n, const char *s)
{
	for (size_t i = 0U; i < n; i++) {
		if (strcmp(names[i], s) == 0) {
			return (int)i;
		}
	}
	return -1;
}

/* ---- state ------------------------------------------------------------------- */

static void print_cfg(const struct shell *sh, const struct remappr_paw3395_cfg *c)
{
	shell_print(sh, "cpi %u x %u  mode %s  lift %s (cal %02x %02x %02x)", c->cpi_x,
		    c->cpi_y, mode_names[c->mode % ARRAY_SIZE(mode_names)],
		    lift_names[c->lift % ARRAY_SIZE(lift_names)], c->cal.a, c->cal.b, c->cal.c);
	shell_print(sh, "snap %s  tune %d deg  swap %d invert-x %d invert-y %d",
		    c->angle_snap ? "on" : "off", c->angle_tune, c->swap_xy, c->invert_x,
		    c->invert_y);
	shell_print(sh, "awake %s  motion active %s", c->force_awake ? "forced" : "auto",
		    c->motion_active_high ? "high" : "low");
	shell_print(sh, "rest set (ms, 0 = as left): run-ds %u r1 %u r1-ds %u r2 %u "
		    "r2-ds %u r3 %u", c->rest.run_downshift_ms, c->rest.rest1_period_ms,
		    c->rest.rest1_downshift_ms, c->rest.rest2_period_ms,
		    c->rest.rest2_downshift_ms, c->rest.rest3_period_ms);
}

static int cmd_info(const struct shell *sh, size_t argc, char **argv)
{
	struct remappr_paw3395_cfg c;
	uint8_t pid = 0U;
	uint8_t rev = 0U;
	int err = remappr_paw3395_get_ids(paw, &pid, &rev);

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	err = err != 0 ? err : remappr_paw3395_get_config(paw, &c);
	if (err != 0) {
		return done(sh, err);
	}
	shell_print(sh, "%s: product 0x%02x revision 0x%02x, %s", paw->name, pid, rev,
		    remappr_paw3395_is_running(paw) ? "running" : "not running");
	print_cfg(sh, &c);
	return 0;
}

static void print_motion(const struct shell *sh, const struct remappr_paw3395_motion *m)
{
	shell_print(sh, "%s%s%s  dx %d dy %d", op_modes[m->op_mode & 3U],
		    m->moved ? " moved" : "", m->lifted ? " lifted" : "", m->dx, m->dy);
	shell_print(sh, "observation 0x%02x  squal %u (%u features; max %u)", m->observation,
		    m->squal, remappr_paw3395_features(m->squal), REMAPPR_PAW3395_SQUAL_MAX);
	shell_print(sh, "rawdata sum %u (avg pixel %u)  max %u  min %u  shutter %u",
		    m->rawdata_sum, remappr_paw3395_avg_rawdata(m->rawdata_sum),
		    m->rawdata_max, m->rawdata_min, m->shutter);
	if (m->has_squal2) {
		shell_print(sh, "squal2 %u", m->squal2);
	}
}

static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	struct remappr_paw3395_motion m;
	struct remappr_paw3395_stats st;
	int err = remappr_paw3395_sample(paw, &m);

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (err == 0) {
		print_motion(sh, &m);
	} else {
		shell_warn(sh, "no fresh sample (%d)", err);
	}
	err = remappr_paw3395_get_stats(paw, &st);
	if (err != 0) {
		return done(sh, err);
	}
	shell_print(sh, "samples %u reports %u lifted %u errors %u resets %u", st.samples,
		    st.reports, st.lifted, st.errors, st.resets);
	return 0;
}

static int cmd_observe(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t val = 0U;
	int err = remappr_paw3395_observe(paw, &val);

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (err == 0 || err == -EIO) {
		shell_print(sh, "chip observation 0x%02x: %s", val, err == 0 ? "ok" : "BAD");
		return err;
	}
	return done(sh, err);
}

/* ---- settings ------------------------------------------------------------------ */

static int cmd_cpi(const struct shell *sh, size_t argc, char **argv)
{
	long x;
	long y;
	int err = parse_long(sh, argv[1], REMAPPR_PAW3395_CPI_MIN, REMAPPR_PAW3395_CPI_MAX, &x);

	y = x;
	if (err == 0 && argc > 2) {
		err = parse_long(sh, argv[2], REMAPPR_PAW3395_CPI_MIN, REMAPPR_PAW3395_CPI_MAX, &y);
	}
	return err != 0 ? err : done(sh, remappr_paw3395_set_cpi_xy(paw, x, y));
}

static int cmd_mode(const struct shell *sh, size_t argc, char **argv)
{
	const int mode = lookup(mode_names, ARRAY_SIZE(mode_names), argv[1]);

	ARG_UNUSED(argc);
	if (mode < 0) {
		shell_error(sh, "mode: hp, lp, office or corded");
		return -EINVAL;
	}
	return done(sh, remappr_paw3395_set_mode(paw, mode));
}

static int cmd_lift(const struct shell *sh, size_t argc, char **argv)
{
	const int lift = lookup(lift_names, ARRAY_SIZE(lift_names), argv[1]);

	ARG_UNUSED(argc);
	if (lift < 0 || (lift == REMAPPR_PAW3395_LIFT_CALIBRATED && !have_found)) {
		shell_error(sh, "lift: 1 or 2 (mm), or cal after a passed liftcal");
		return -EINVAL;
	}
	return done(sh, remappr_paw3395_set_lift(paw, lift, &found));
}

static int cmd_snap(const struct shell *sh, size_t argc, char **argv)
{
	bool on;

	ARG_UNUSED(argc);
	return parse_bool(sh, argv[1], &on) != 0 ? -EINVAL
						 : done(sh, remappr_paw3395_set_angle_snap(paw, on));
}

static int cmd_tune(const struct shell *sh, size_t argc, char **argv)
{
	long deg;

	ARG_UNUSED(argc);
	if (parse_long(sh, argv[1], -REMAPPR_PAW3395_ANGLE_TUNE_MAX,
		       REMAPPR_PAW3395_ANGLE_TUNE_MAX, &deg) != 0) {
		return -EINVAL;
	}
	return done(sh, remappr_paw3395_set_angle_tune(paw, (int8_t)deg));
}

static int cmd_axis(const struct shell *sh, size_t argc, char **argv)
{
	bool v[3];

	ARG_UNUSED(argc);
	for (size_t i = 0U; i < ARRAY_SIZE(v); i++) {
		if (parse_bool(sh, argv[1 + i], &v[i]) != 0) {
			return -EINVAL;
		}
	}
	return done(sh, remappr_paw3395_set_axis(paw, v[0], v[1], v[2]));
}

static int cmd_awake(const struct shell *sh, size_t argc, char **argv)
{
	bool on;

	ARG_UNUSED(argc);
	return parse_bool(sh, argv[1], &on) != 0 ? -EINVAL
						 : done(sh, remappr_paw3395_set_awake(paw, on));
}

static int cmd_rest(const struct shell *sh, size_t argc, char **argv)
{
	struct remappr_paw3395_rest r = {0};
	uint32_t *f[] = {&r.run_downshift_ms, &r.rest1_period_ms, &r.rest1_downshift_ms,
			 &r.rest2_period_ms, &r.rest2_downshift_ms, &r.rest3_period_ms};

	for (size_t i = 1U; i < argc && i <= ARRAY_SIZE(f); i++) {
		long v;

		if (parse_long(sh, argv[i], 0, 10000000, &v) != 0) {
			return -EINVAL;
		}
		*f[i - 1U] = (uint32_t)v;
	}
	int err = argc > 1 ? remappr_paw3395_set_rest(paw, &r) : 0;

	err = err != 0 ? err : remappr_paw3395_get_rest(paw, &r);
	if (err != 0) {
		return done(sh, err);
	}
	shell_print(sh, "run->rest1 %u ms  rest1 %u ms, ->rest2 %u ms  rest2 %u ms, ->rest3 "
		    "%u ms  rest3 %u ms", r.run_downshift_ms, r.rest1_period_ms,
		    r.rest1_downshift_ms, r.rest2_period_ms, r.rest2_downshift_ms,
		    r.rest3_period_ms);
	return 0;
}

/* ---- procedures ------------------------------------------------------------------ */

static int cmd_shutdown(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	return done(sh, remappr_paw3395_shutdown(paw));
}

static int cmd_wake(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	return done(sh, remappr_paw3395_wake(paw));
}

static int cmd_frame(const struct shell *sh, size_t argc, char **argv)
{
	char row[REMAPPR_PAW3395_FRAME_SIDE * 2U + 1U];
	uint32_t sum = 0U;
	uint8_t lo = 0xFFU;
	uint8_t hi = 0U;
	int err = remappr_paw3395_grab_frame(paw, frame);

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (err != 0) {
		return done(sh, err);
	}
	for (size_t y = 0U; y < REMAPPR_PAW3395_FRAME_SIDE; y++) {
		for (size_t x = 0U; x < REMAPPR_PAW3395_FRAME_SIDE; x++) {
			const uint8_t px = frame[y * REMAPPR_PAW3395_FRAME_SIDE + x];

			bin2hex(&px, 1U, &row[x * 2U], 3U);
			sum += px;
			lo = MIN(lo, px);
			hi = MAX(hi, px);
		}
		shell_print(sh, "%s", row);
	}
	shell_print(sh, "pixels min %u max %u mean %u", lo, hi,
		    sum / REMAPPR_PAW3395_FRAME_PIXELS);
	return 0;
}

static int cmd_liftcal_start(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	int err = remappr_paw3395_lift_cal_start(paw);

	if (err == 0) {
		shell_print(sh, "move the mouse over the whole surface (> 20 in), then "
			    "\"paw3395 liftcal stop\"");
	}
	return done(sh, err);
}

static int cmd_liftcal_stop(const struct shell *sh, size_t argc, char **argv)
{
	struct remappr_paw3395_lift_cal cal;
	int err = remappr_paw3395_lift_cal_stop(paw, &cal);

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (err == -EAGAIN) {
		shell_warn(sh, "calibration failed: back on 1 mm; start again");
		return err;
	}
	if (err == 0) {
		found = cal;
		have_found = true;
		shell_print(sh, "passed: VarA 0x%02x VarB 0x%02x VarC 0x%02x; \"liftcal aid\" "
			    "(optional), then \"lift cal\"", cal.a, cal.b, cal.c);
	}
	return done(sh, err);
}

static int cmd_liftcal_aid(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!have_found) {
		shell_error(sh, "run a passing liftcal first");
		return -EINVAL;
	}
	int err = remappr_paw3395_lift_cal_aid(paw, &found);

	if (err == 0) {
		shell_print(sh, "keep moving the mouse; \"liftcal status\" until done");
	}
	return done(sh, err);
}

static int cmd_liftcal_status(const struct shell *sh, size_t argc, char **argv)
{
	struct remappr_paw3395_lift_cal cal;
	uint32_t n = 0U;
	int err = remappr_paw3395_lift_cal_aid_result(paw, &cal, &n);

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (err == -EBUSY || err == -ENODATA) {
		shell_print(sh, "aided: %s, %u / %u bursts", err == -EBUSY ? "counting" : "not run",
			    n, REMAPPR_PAW3395_AID_SAMPLES);
		return 0;
	}
	if (err == 0) {
		found = cal;
		shell_print(sh, "aided: done; VarA 0x%02x VarB 0x%02x VarC 0x%02x", cal.a, cal.b,
			    cal.c);
	}
	return done(sh, err);
}

/* ---- registers ------------------------------------------------------------------- */

static int cmd_reg(const struct shell *sh, size_t argc, char **argv)
{
	long addr;
	long val;
	uint8_t got = 0U;

	if (parse_long(sh, argv[1], 0, 0x7FFF, &addr) != 0) {
		return -EINVAL;
	}
	if (argc > 2) {
		if (parse_long(sh, argv[2], 0, 0xFF, &val) != 0) {
			return -EINVAL;
		}
		return done(sh, remappr_paw3395_reg_write(paw, (uint16_t)addr, (uint8_t)val));
	}
	int err = remappr_paw3395_reg_read(paw, (uint16_t)addr, &got);

	if (err == 0) {
		shell_print(sh, "0x%04lx = 0x%02x", addr, got);
	}
	return done(sh, err);
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_liftcal,
	SHELL_CMD(start, NULL, "Begin (mouse on the surface)", cmd_liftcal_start),
	SHELL_CMD(stop, NULL, "End: pass (VarA..C) or fail", cmd_liftcal_stop),
	SHELL_CMD(aid, NULL, "Firmware-aided refinement: count 3000 moving bursts",
		  cmd_liftcal_aid),
	SHELL_CMD(status, NULL, "Aided refinement progress / result", cmd_liftcal_status),
	SHELL_SUBCMD_SET_END);

SHELL_STATIC_SUBCMD_SET_CREATE(sub_paw3395,
	SHELL_CMD(info, NULL, "IDs, state and settings", cmd_info),
	SHELL_CMD(stats, NULL, "A fresh sample and the counters", cmd_stats),
	SHELL_CMD(observe, NULL, "Chip_Observation health check (~0.5 s)", cmd_observe),
	SHELL_CMD_ARG(cpi, NULL, "<cpi> [<cpi-y>]", cmd_cpi, 2, 1),
	SHELL_CMD_ARG(mode, NULL, "<hp|lp|office|corded>", cmd_mode, 2, 0),
	SHELL_CMD_ARG(lift, NULL, "<1|2|cal>", cmd_lift, 2, 0),
	SHELL_CMD_ARG(snap, NULL, "<on|off> angle snap", cmd_snap, 2, 0),
	SHELL_CMD_ARG(tune, NULL, "<degrees -30..30> angle tune", cmd_tune, 2, 0),
	SHELL_CMD_ARG(axis, NULL, "<swap> <invert-x> <invert-y> (on|off)", cmd_axis, 4, 0),
	SHELL_CMD_ARG(awake, NULL, "<on|off> rest modes off", cmd_awake, 2, 0),
	SHELL_CMD_ARG(rest, NULL,
		      "[<run-ds> <r1> <r1-ds> <r2> <r2-ds> <r3>] ms, 0 keeps; none prints",
		      cmd_rest, 1, 6),
	SHELL_CMD(shutdown, NULL, "Enter shutdown", cmd_shutdown),
	SHELL_CMD(wake, NULL, "Leave shutdown (power-up again)", cmd_wake),
	SHELL_CMD(frame, NULL, "Grab a 36x36 RawData frame (hold still)", cmd_frame),
	SHELL_CMD(liftcal, &sub_liftcal, "Manual lift cut-off calibration", NULL),
	SHELL_CMD_ARG(reg, NULL, "<addr|0xBBRR banked> [<value>]", cmd_reg, 2, 1),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(paw3395, &sub_paw3395, "PixArt PAW3395 motion sensor", NULL);
