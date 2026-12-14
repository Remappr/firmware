/*
 * Control-plane rebind window tests (§19, Phase I glue slice 3). The pure timing
 * FSM (lib/control_auth/bind_window.c) is driven with an injected clock through
 * open/expire/close/re-arm; the singleton glue (subsys/remappr/control_auth/
 * bind_presence.c) is driven over k_uptime to prove presence gating and the
 * one-rebind-per-window consume. A presence-gated rebind is the only path that
 * may replace an existing bond; a factory-fresh device needs no window.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_auth.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

/* ---- pure FSM (injected clock) --------------------------------------- */

ZTEST(control_bind_window, test_zero_init_is_closed)
{
	struct remappr_control_bind_window w = {0};

	zassert_false(remappr_control_bind_window_is_open(&w, 0),
		      "a zero-initialised window is closed");
}

ZTEST(control_bind_window, test_open_then_expires_by_clock)
{
	struct remappr_control_bind_window w = {0};

	/* deadline = 1000 + 5000 = 6000. */
	remappr_control_bind_window_open(&w, 1000, 5000);
	zassert_true(remappr_control_bind_window_is_open(&w, 1000), "open at start");
	zassert_true(remappr_control_bind_window_is_open(&w, 5999), "open before");
	zassert_false(remappr_control_bind_window_is_open(&w, 6000),
		      "closed at the deadline (strict <)");
	zassert_false(remappr_control_bind_window_is_open(&w, 7000), "closed after");
}

ZTEST(control_bind_window, test_close_before_deadline)
{
	struct remappr_control_bind_window w = {0};

	remappr_control_bind_window_open(&w, 1000, 5000);
	remappr_control_bind_window_close(&w);
	zassert_false(remappr_control_bind_window_is_open(&w, 2000),
		      "an explicit close beats the deadline");
	/* Idempotent. */
	remappr_control_bind_window_close(&w);
	zassert_false(remappr_control_bind_window_is_open(&w, 2000), "still closed");
}

ZTEST(control_bind_window, test_zero_duration_never_opens)
{
	struct remappr_control_bind_window w = {0};

	remappr_control_bind_window_open(&w, 1000, 0);
	zassert_false(remappr_control_bind_window_is_open(&w, 1000),
		      "zero duration expires immediately (deadline == now)");
}

ZTEST(control_bind_window, test_reopen_rearms)
{
	struct remappr_control_bind_window w = {0};

	remappr_control_bind_window_open(&w, 1000, 5000);
	zassert_false(remappr_control_bind_window_is_open(&w, 7000), "expired");
	/* A later open re-arms from the new clock. */
	remappr_control_bind_window_open(&w, 7000, 5000);
	zassert_true(remappr_control_bind_window_is_open(&w, 7000), "re-armed");
	zassert_true(remappr_control_bind_window_is_open(&w, 11999), "open before");
	zassert_false(remappr_control_bind_window_is_open(&w, 12000), "new deadline");
}

ZTEST(control_bind_window, test_reopen_while_open_extends)
{
	struct remappr_control_bind_window w = {0};

	/* Re-opening a STILL-LIVE window slides the deadline forward (extend), not
	 * a no-op — the documented "a later open re-arms it" contract. */
	remappr_control_bind_window_open(&w, 1000, 5000); /* deadline 6000 */
	zassert_true(remappr_control_bind_window_is_open(&w, 4000), "live");
	remappr_control_bind_window_open(&w, 4000, 5000); /* deadline 9000 */
	zassert_true(remappr_control_bind_window_is_open(&w, 8000),
		     "extended past the original 6000 deadline");
	zassert_false(remappr_control_bind_window_is_open(&w, 9000), "new deadline");
}

ZTEST(control_bind_window, test_deadline_math_is_64bit)
{
	struct remappr_control_bind_window w = {0};
	uint64_t now = 0xFFFFFFFFULL; /* > UINT32_MAX ms uptime (~49.7 days) */

	/* deadline = now + 5000 must be computed in 64-bit, not truncated to 32. */
	remappr_control_bind_window_open(&w, now, 5000);
	zassert_true(remappr_control_bind_window_is_open(&w, now),
		     "open at a >32-bit now");
	zassert_true(remappr_control_bind_window_is_open(&w, now + 4999), "open before");
	zassert_false(remappr_control_bind_window_is_open(&w, now + 5000),
		      "closed at the >32-bit deadline");
}

ZTEST(control_bind_window, test_null_is_safe)
{
	/* No crash, and a NULL window is never open. */
	remappr_control_bind_window_open(NULL, 1000, 5000);
	remappr_control_bind_window_close(NULL);
	zassert_false(remappr_control_bind_window_is_open(NULL, 1000), "NULL closed");
}

/* ---- singleton glue (k_uptime, presence injected) -------------------- */

ZTEST(control_bind_window, test_bootstrap_without_presence_stays_closed)
{
	remappr_control_bind_bootstrap(false);
	zassert_false(remappr_control_bind_active(),
		      "no presence -> no rebind window");
}

ZTEST(control_bind_window, test_bootstrap_with_presence_opens_and_consume_closes)
{
	/* default window CONFIG_REMAPPR_CONTROL_BIND_WINDOW_MS (30 s) >> test time. */
	remappr_control_bind_bootstrap(true);
	zassert_true(remappr_control_bind_active(), "presence -> window open");

	/* One rebind per window: consuming it closes the window. */
	remappr_control_bind_consumed();
	zassert_false(remappr_control_bind_active(), "consumed -> closed");
}

ZTEST(control_bind_window, test_unconsumed_window_stays_active)
{
	/* Documents the caller's obligation (remappr_control_bind_consumed): WITHOUT
	 * a consume, the window stays open across reads — a second host would pass
	 * the gate. The transport MUST consume on a successful rebind. */
	remappr_control_bind_bootstrap(true);
	zassert_true(remappr_control_bind_active(), "first read open");
	zassert_true(remappr_control_bind_active(),
		     "still open without consume (caller must consume on success)");
}

ZTEST(control_bind_window, test_glue_window_expires_by_uptime)
{
	/* The security-critical guarantee: the window self-closes when uptime passes
	 * the deadline even if nobody consumes it. prj.conf pins a small window. */
	remappr_control_bind_bootstrap(true);
	zassert_true(remappr_control_bind_active(), "open right after bootstrap");
	k_msleep(CONFIG_REMAPPR_CONTROL_BIND_WINDOW_MS + 50);
	zassert_false(remappr_control_bind_active(),
		      "window auto-closes by uptime without a consume");
}

/* Reset the shared singleton before each glue case so order can't leak state. */
static void bind_before(void *f)
{
	ARG_UNUSED(f);
	remappr_control_bind_consumed();
}

ZTEST_SUITE(control_bind_window, NULL, NULL, bind_before, NULL, NULL);
