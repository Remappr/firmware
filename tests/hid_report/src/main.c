/*
 * Unit tests for the pure keyboard HID report codec (lib/hid_report).
 * Runs on native_sim — no USB controller needed.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

ZTEST(hid_report, test_nkro_limited_zero_is_unbounded)
{
	struct remappr_kbd_state s;
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];
	uint8_t lim[REMAPPR_KBD_NKRO_LEN];
	const uint8_t keys[] = {USAGE_A, USAGE_B, USAGE_C, USAGE_D,
				USAGE_E, USAGE_F, USAGE_G};

	remappr_kbd_reset(&s);
	remappr_kbd_set_modifiers(&s, 0x11);
	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		remappr_kbd_set_key(&s, keys[i], true);
	}

	/* max_keys == 0 is byte-identical to the plain NKRO build. */
	remappr_kbd_build_nkro(&s, nkro);
	zassert_equal(remappr_kbd_build_nkro_limited(&s, lim, 0),
		      REMAPPR_KBD_NKRO_LEN);
	zassert_mem_equal(lim, nkro, REMAPPR_KBD_NKRO_LEN,
			  "limited(0) differs from build_nkro");
}

ZTEST(hid_report, test_nkro_limited_caps_to_six)
{
	struct remappr_kbd_state s;
	uint8_t lim[REMAPPR_KBD_NKRO_LEN];
	/* 7 keys, in range 0x04..0x0A, so the 6 lowest usages survive. */
	const uint8_t keep[] = {USAGE_A, USAGE_B, USAGE_C,
				USAGE_D, USAGE_E, USAGE_F};

	remappr_kbd_reset(&s);
	remappr_kbd_set_modifiers(&s, 0x22);
	remappr_kbd_set_key(&s, USAGE_G, true); /* highest code, dropped by cap */
	for (size_t i = 0; i < ARRAY_SIZE(keep); i++) {
		remappr_kbd_set_key(&s, keep[i], true);
	}

	zassert_equal(remappr_kbd_build_nkro_limited(&s, lim,
						     REMAPPR_KBD_BOOT_SLOTS),
		      REMAPPR_KBD_NKRO_LEN);

	/* Modifiers are always reported in full. */
	zassert_equal(lim[0], 0x22, "modifiers dropped by the cap");

	/* The six lowest usages survive; the seventh (highest) is dropped. */
	for (size_t i = 0; i < ARRAY_SIZE(keep); i++) {
		zassert_true(BIT_SET(&lim[1], keep[i]),
			     "kept key 0x%02x missing under cap", keep[i]);
	}
	zassert_false(BIT_SET(&lim[1], USAGE_G),
		      "7th key 0x%02x should be dropped by the 6KRO cap",
		      USAGE_G);
}

ZTEST(hid_report, test_nkro_limited_under_cap_unchanged)
{
	struct remappr_kbd_state s;
	uint8_t lim[REMAPPR_KBD_NKRO_LEN];

	remappr_kbd_reset(&s);
	remappr_kbd_set_key(&s, USAGE_A, true);
	remappr_kbd_set_key(&s, USAGE_C, true);

	/* Two keys, cap of six: both present, nothing dropped. */
	remappr_kbd_build_nkro_limited(&s, lim, REMAPPR_KBD_BOOT_SLOTS);
	zassert_true(BIT_SET(&lim[1], USAGE_A), "A dropped below the cap");
	zassert_true(BIT_SET(&lim[1], USAGE_C), "C dropped below the cap");
}

ZTEST(hid_report, test_modifier_key_usage)
{
	struct remappr_kbd_state s;

	remappr_kbd_reset(&s);

	/* 0xE0 (LeftCtrl) -> modifier bit 0; 0xE7 (RightGUI) -> bit 7. */
	zassert_true(remappr_kbd_set_modifier_key(&s, 0xE0, true),
		     "0xE0 not recognized as a modifier usage");
	zassert_equal(s.modifiers, 0x01, "LeftCtrl should be bit 0");

	zassert_true(remappr_kbd_set_modifier_key(&s, 0xE7, true));
	zassert_equal(s.modifiers, 0x81, "RightGUI should be bit 7");

	/* Release clears only that bit. */
	zassert_true(remappr_kbd_set_modifier_key(&s, 0xE0, false));
	zassert_equal(s.modifiers, 0x80, "LeftCtrl release should clear bit 0");

	/* Modifier usages never touch the key bitmap. */
	for (size_t i = 0; i < REMAPPR_KBD_BITMAP_BYTES; i++) {
		zassert_equal(s.bitmap[i], 0, "modifier leaked into bitmap[%zu]", i);
	}
}

ZTEST(hid_report, test_modifier_key_rejects_non_modifier)
{
	struct remappr_kbd_state s;

	remappr_kbd_reset(&s);
	remappr_kbd_set_modifiers(&s, 0x55);

	/* An ordinary key and the boundaries just outside 0xE0..0xE7 are rejected
	 * and leave the modifier byte untouched (caller falls back to set_key). */
	zassert_false(remappr_kbd_set_modifier_key(&s, USAGE_A, true));
	zassert_false(remappr_kbd_set_modifier_key(&s, 0xDF, true));
	zassert_false(remappr_kbd_set_modifier_key(&s, 0xE8, true));
	zassert_equal(s.modifiers, 0x55, "non-modifier usage changed modifiers");
}

ZTEST_SUITE(hid_report, NULL, NULL, NULL, NULL, NULL);

/* Audit 2026-11 #50: international and LANG keys (Ro 0x87, Yen 0x89, Hangul
 * 0x90, keypad comma 0x85) are in the bitmap and the boot report; 0xA8 is not. */
ZTEST(hid_report, test_international_keys)
{
	struct remappr_kbd_state st;
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];
	uint8_t boot[REMAPPR_KBD_BOOT_LEN];

	remappr_kbd_reset(&st);
	remappr_kbd_set_key(&st, 0x87, true);
	remappr_kbd_set_key(&st, 0x90, true);
	remappr_kbd_set_key(&st, 0xA8, true); /* past the range: ignored */
	zassert_equal(remappr_kbd_build_nkro(&st, nkro), 22U);
	zassert_equal(nkro[1 + (0x87 >> 3)], 1U << (0x87 & 7));
	zassert_equal(nkro[1 + (0x90 >> 3)], 1U << (0x90 & 7));
	(void)remappr_kbd_build_boot(&st, boot);
	zassert_equal(boot[2], 0x87);
	zassert_equal(boot[3], 0x90);
	zassert_equal(boot[4], 0x00);
}

/* ---- system-control descriptor (REMAPPR_HID_SYSTEM_REPORT_DESC) ---------------- */

#include <remappr/hid_report_desc.h>

/* Walk the short items of a report descriptor and pull out the System Control
 * array's Usage Min/Max (unsigned) and Logical Min/Max (signed, per HID 1.11
 * §6.2.2.7: a 1-byte 0x81 is -127). */
struct sysctrl_items {
	uint32_t usage_min, usage_max;
	int32_t logical_min, logical_max;
};

static struct sysctrl_items parse_sysctrl(const uint8_t *d, size_t len)
{
	struct sysctrl_items it = {0};

	for (size_t i = 0; i < len;) {
		const uint8_t prefix = d[i];
		const size_t sz = (prefix & 0x3U) == 3U ? 4U : (prefix & 0x3U);
		uint32_t u = 0;

		zassert_true(i + 1U + sz <= len, "truncated item at %zu", i);
		for (size_t b = 0; b < sz; b++) {
			u |= (uint32_t)d[i + 1U + b] << (8U * b);
		}
		const int32_t s = sz == 1U ? (int8_t)u : sz == 2U ? (int16_t)u : (int32_t)u;

		switch (prefix & 0xFCU) {
		case 0x18: it.usage_min = u; break;   /* Usage Minimum (local) */
		case 0x28: it.usage_max = u; break;   /* Usage Maximum (local) */
		case 0x14: it.logical_min = s; break; /* Logical Minimum (global) */
		case 0x24: it.logical_max = s; break; /* Logical Maximum (global) */
		default: break;
		}
		i += 1U + sz;
	}
	return it;
}

static bool usage_declared(const struct sysctrl_items *it, uint32_t usage)
{
	return usage >= it->usage_min && usage <= it->usage_max &&
	       (int32_t)usage >= it->logical_min && (int32_t)usage <= it->logical_max;
}

/* Axes (0x30..0x38) or System D-Pad (0x90..0x93) in the System Control array
 * make Linux map ABS_* / D-pad and udev tag the interface ID_INPUT_JOYSTICK. */
ZTEST(hid_report, test_sysctrl_desc_no_joystick_usages)
{
	static const uint8_t desc[] = {REMAPPR_HID_SYSTEM_REPORT_DESC};
	const struct sysctrl_items it = parse_sysctrl(desc, sizeof(desc));

	for (uint32_t u = 0x30; u <= 0x38; u++) {
		zassert_false(usage_declared(&it, u), "axis usage 0x%02x declared", u);
	}
	for (uint32_t u = 0x90; u <= 0x93; u++) {
		zassert_false(usage_declared(&it, u), "D-pad usage 0x%02x declared", u);
	}
	/* Power Down / Sleep / Wake Up stay sendable (RSC_POWER/SLEEP/WAKE). */
	zassert_true(usage_declared(&it, 0x81));
	zassert_true(usage_declared(&it, 0x82));
	zassert_true(usage_declared(&it, 0x83));
	/* Release (0) lies outside Logical Min..Max: "no control asserted". */
	zassert_true(it.logical_min > 0);
	/* Array: logical value == usage (index offset 0). */
	zassert_equal(it.logical_min, (int32_t)it.usage_min);
	zassert_equal(it.logical_max, (int32_t)it.usage_max);
}
