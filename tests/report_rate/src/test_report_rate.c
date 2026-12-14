/*
 * HID report-rate clamp/mask unit tests (spec §7.4 report-rate ceiling): a
 * desired rate snaps DOWN to the highest supported step within min(USB, radio)
 * ceilings; a 0 cap means that transport leg is absent. Pure, native_sim-tested.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest assertions over pure clamp/mask helpers, no abstraction

#include <remappr/report_rate.h>
#include <zephyr/ztest.h>

/* ---- step table --------------------------------------------------------- */

ZTEST(report_rate, test_steps_are_ascending_and_known)
{
	zassert_equal(remappr_report_rate_steps[0], 125U);
	zassert_equal(remappr_report_rate_steps[REMAPPR_REPORT_RATE_STEP_COUNT - 1U],
		      8000U);
	for (size_t i = 1U; i < REMAPPR_REPORT_RATE_STEP_COUNT; i++) {
		zassert_true(remappr_report_rate_steps[i] >
			     remappr_report_rate_steps[i - 1U]);
	}
}

/* ---- clamp: no ceiling (both caps 0) ------------------------------------ */

ZTEST(report_rate, test_clamp_exact_step_passes_through)
{
	zassert_equal(remappr_report_rate_clamp(1000U, 0U, 0U), 1000U);
	zassert_equal(remappr_report_rate_clamp(125U, 0U, 0U), 125U);
	zassert_equal(remappr_report_rate_clamp(8000U, 0U, 0U), 8000U);
}

ZTEST(report_rate, test_clamp_snaps_down_to_nearest_step)
{
	/* 1499 -> 1000 (next step 2000 is above desired) */
	zassert_equal(remappr_report_rate_clamp(1499U, 0U, 0U), 1000U);
	/* 999 -> 500 */
	zassert_equal(remappr_report_rate_clamp(999U, 0U, 0U), 500U);
	/* 8001 -> 8000 (cap at the top step) */
	zassert_equal(remappr_report_rate_clamp(8001U, 0U, 0U), 8000U);
}

ZTEST(report_rate, test_clamp_below_lowest_step_is_zero)
{
	/* 100 < 125 -> no step qualifies -> 0 (caller returns ERR_ARG) */
	zassert_equal(remappr_report_rate_clamp(100U, 0U, 0U), 0U);
	zassert_equal(remappr_report_rate_clamp(0U, 0U, 0U), 0U);
}

/* ---- clamp: transport ceilings ------------------------------------------ */

ZTEST(report_rate, test_clamp_usb_cap_limits_result)
{
	/* USB-FS keyboard: 1000 Hz hard cap. Desired 4000 -> 1000. */
	zassert_equal(remappr_report_rate_clamp(4000U, 1000U, 0U), 1000U);
	/* Desired below the cap is unaffected. */
	zassert_equal(remappr_report_rate_clamp(500U, 1000U, 0U), 500U);
}

ZTEST(report_rate, test_clamp_takes_min_of_usb_and_radio)
{
	/* min(USB 1000, radio 2000) = 1000; desired 8000 -> 1000. */
	zassert_equal(remappr_report_rate_clamp(8000U, 1000U, 2000U), 1000U);
	/* min(USB 2000, radio 500) = 500; desired 8000 -> 500. */
	zassert_equal(remappr_report_rate_clamp(8000U, 2000U, 500U), 500U);
}

ZTEST(report_rate, test_clamp_zero_cap_leg_is_ignored)
{
	/* radio absent (0): only the USB cap binds. */
	zassert_equal(remappr_report_rate_clamp(8000U, 2000U, 0U), 2000U);
	/* USB absent (0): only the radio cap binds (a wireless-only node). */
	zassert_equal(remappr_report_rate_clamp(8000U, 0U, 1000U), 1000U);
}

ZTEST(report_rate, test_clamp_cap_below_lowest_step_is_zero)
{
	/* A 100 Hz cap admits no supported step -> 0. */
	zassert_equal(remappr_report_rate_clamp(1000U, 100U, 0U), 0U);
}

/* ---- supported_mask ----------------------------------------------------- */

ZTEST(report_rate, test_mask_all_steps_when_uncapped)
{
	/* both caps 0 -> every step deliverable -> low 7 bits set. */
	zassert_equal(remappr_report_rate_supported_mask(0U, 0U), 0x7FU);
}

ZTEST(report_rate, test_mask_narrows_to_ceiling)
{
	/* USB-FS 1000 cap: steps 125/250/500/1000 (bits 0..3) = 0x0F. */
	zassert_equal(remappr_report_rate_supported_mask(1000U, 0U), 0x0FU);
	/* min(1000, 2000) = 1000 -> same 0x0F. */
	zassert_equal(remappr_report_rate_supported_mask(1000U, 2000U), 0x0FU);
	/* 500 cap: bits 0..2 = 0x07. */
	zassert_equal(remappr_report_rate_supported_mask(500U, 0U), 0x07U);
}

ZTEST(report_rate, test_mask_empty_when_ceiling_below_lowest)
{
	zassert_equal(remappr_report_rate_supported_mask(100U, 0U), 0x00U);
}

ZTEST(report_rate, test_wait_unpaced_is_always_now)
{
	zassert_equal(remappr_report_rate_wait_us(100U, 99U, 0U), 0U);
}

ZTEST(report_rate, test_wait_until_the_period_is_up)
{
	/* 500 Hz = one report per 2000 µs. */
	zassert_equal(remappr_report_rate_wait_us(10500U, 10000U, 500U), 1500U);
	zassert_equal(remappr_report_rate_wait_us(12000U, 10000U, 500U), 0U);
	zassert_equal(remappr_report_rate_wait_us(15000U, 10000U, 500U), 0U);
}

ZTEST(report_rate, test_wait_across_clock_wrap)
{
	/* The last report 300 µs before the u32 wrap, now 200 µs after it. */
	zassert_equal(remappr_report_rate_wait_us(200U, UINT32_MAX - 299U, 1000U),
		      500U);
}

ZTEST_SUITE(report_rate, NULL, NULL, NULL, NULL, NULL);
