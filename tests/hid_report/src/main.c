/*
 * Unit tests for the pure keyboard HID report codec (lib/hid_report).
 * Runs on native_sim — no USB controller needed.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/hid_report.h>

#include <zephyr/ztest.h>

/* A few HID usage IDs (Keyboard/Keypad page). */
#define USAGE_A 0x04
#define USAGE_B 0x05
#define USAGE_C 0x06
#define USAGE_D 0x07
#define USAGE_E 0x08
#define USAGE_F 0x09
#define USAGE_G 0x0A
#define USAGE_Q 0x14

#define BIT_SET(bitmap, usage) \
	((bitmap)[(usage) >> 3] & (1U << ((usage) & 0x7)))

ZTEST(hid_report, test_reset_is_empty)
{
	struct remappr_kbd_state s;
	uint8_t boot[REMAPPR_KBD_BOOT_LEN];
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];

	remappr_kbd_reset(&s);

	zassert_equal(remappr_kbd_build_boot(&s, boot), REMAPPR_KBD_BOOT_LEN);
	zassert_equal(remappr_kbd_build_nkro(&s, nkro), REMAPPR_KBD_NKRO_LEN);

	for (size_t i = 0; i < REMAPPR_KBD_BOOT_LEN; i++) {
		zassert_equal(boot[i], 0, "boot[%zu] not zero", i);
	}
	for (size_t i = 0; i < REMAPPR_KBD_NKRO_LEN; i++) {
		zassert_equal(nkro[i], 0, "nkro[%zu] not zero", i);
	}
}

ZTEST(hid_report, test_single_key)
{
	struct remappr_kbd_state s;
	uint8_t boot[REMAPPR_KBD_BOOT_LEN];
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];

	remappr_kbd_reset(&s);
	remappr_kbd_set_key(&s, USAGE_A, true);

	/* Boot: modifier 0, reserved 0, first slot = usage. */
	remappr_kbd_build_boot(&s, boot);
	zassert_equal(boot[0], 0);
	zassert_equal(boot[1], 0);
	zassert_equal(boot[2], USAGE_A);
	zassert_equal(boot[3], 0);

	/* NKRO: modifier byte then bitmap with the matching bit set. */
	remappr_kbd_build_nkro(&s, nkro);
	zassert_equal(nkro[0], 0);
	zassert_true(BIT_SET(&nkro[1], USAGE_A), "A bit not set");
	zassert_false(BIT_SET(&nkro[1], USAGE_B), "B bit unexpectedly set");
}

ZTEST(hid_report, test_clear_key)
{
	struct remappr_kbd_state s;
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];

	remappr_kbd_reset(&s);
	remappr_kbd_set_key(&s, USAGE_A, true);
	remappr_kbd_set_key(&s, USAGE_B, true);
	remappr_kbd_set_key(&s, USAGE_A, false);

	remappr_kbd_build_nkro(&s, nkro);
	zassert_false(BIT_SET(&nkro[1], USAGE_A), "A still set after release");
	zassert_true(BIT_SET(&nkro[1], USAGE_B), "B should remain set");
}

ZTEST(hid_report, test_boot_orders_ascending)
{
	struct remappr_kbd_state s;
	uint8_t boot[REMAPPR_KBD_BOOT_LEN];

	remappr_kbd_reset(&s);
	/* Press out of order; boot report walks usages ascending. */
	remappr_kbd_set_key(&s, USAGE_Q, true);
	remappr_kbd_set_key(&s, USAGE_A, true);
	remappr_kbd_set_key(&s, USAGE_C, true);

	remappr_kbd_build_boot(&s, boot);
	zassert_equal(boot[2], USAGE_A);
	zassert_equal(boot[3], USAGE_C);
	zassert_equal(boot[4], USAGE_Q);
	zassert_equal(boot[5], 0);
}

ZTEST(hid_report, test_boot_rollover)
{
	struct remappr_kbd_state s;
	uint8_t boot[REMAPPR_KBD_BOOT_LEN];
	const uint8_t keys[] = {USAGE_A, USAGE_B, USAGE_C, USAGE_D,
				USAGE_E, USAGE_F, USAGE_G};

	remappr_kbd_reset(&s);
	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		remappr_kbd_set_key(&s, keys[i], true);
	}

	/* 7 keys > 6 slots: every slot becomes 0x01 (ErrorRollOver). */
	remappr_kbd_build_boot(&s, boot);
	for (size_t i = 0; i < REMAPPR_KBD_BOOT_SLOTS; i++) {
		zassert_equal(boot[2 + i], 0x01, "slot %zu not rollover", i);
	}
}

ZTEST(hid_report, test_nkro_no_rollover)
{
	struct remappr_kbd_state s;
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];
	const uint8_t keys[] = {USAGE_A, USAGE_B, USAGE_C, USAGE_D,
				USAGE_E, USAGE_F, USAGE_G};

	remappr_kbd_reset(&s);
	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		remappr_kbd_set_key(&s, keys[i], true);
	}

	/* All 7 keys present in the NKRO bitmap — no cap. */
	remappr_kbd_build_nkro(&s, nkro);
	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		zassert_true(BIT_SET(&nkro[1], keys[i]),
			     "key 0x%02x missing from NKRO", keys[i]);
	}
}

ZTEST(hid_report, test_modifiers)
{
	struct remappr_kbd_state s;
	uint8_t boot[REMAPPR_KBD_BOOT_LEN];
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];

	remappr_kbd_reset(&s);
	remappr_kbd_set_modifiers(&s, 0x22); /* L-Shift | R-Shift */

	remappr_kbd_build_boot(&s, boot);
	remappr_kbd_build_nkro(&s, nkro);
	zassert_equal(boot[0], 0x22);
	zassert_equal(nkro[0], 0x22);
}

ZTEST(hid_report, test_out_of_range_ignored)
{
	struct remappr_kbd_state s;
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];

	remappr_kbd_reset(&s);
	remappr_kbd_set_key(&s, 0x00, true);                       /* ignored */
	remappr_kbd_set_key(&s, REMAPPR_KBD_USAGE_MAX + 1, true);  /* ignored */

	remappr_kbd_build_nkro(&s, nkro);
	for (size_t i = 0; i < REMAPPR_KBD_NKRO_LEN; i++) {
		zassert_equal(nkro[i], 0, "nkro[%zu] not zero", i);
	}

	/* Boundary usage is accepted. */
	remappr_kbd_set_key(&s, REMAPPR_KBD_USAGE_MAX, true);
	remappr_kbd_build_nkro(&s, nkro);
	zassert_true(BIT_SET(&nkro[1], REMAPPR_KBD_USAGE_MAX),
		     "max usage not set");
}

ZTEST_SUITE(hid_report, NULL, NULL, NULL, NULL, NULL);
