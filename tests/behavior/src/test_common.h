/*
 * Shared harness for the behavior-engine unit suites.
 *
 * Captures every settled HID report the engine emits (deduplicated against the
 * previous report so byte-exact trace-replay assertions stay clean) into a
 * global ring, and offers small builders + accessors used across suites.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_TEST_BEHAVIOR_COMMON_H_
#define REMAPPR_TEST_BEHAVIOR_COMMON_H_

#include <remappr/behavior.h>
#include <string.h>

/* A few HID usages (Keyboard/Keypad page). */
#define U_A 0x04
#define U_B 0x05
#define U_C 0x06
#define U_D 0x07
#define U_E 0x08
#define U_X 0x1B
#define U_1 0x1E
#define U_LCTRL 0xE0
#define U_LSHIFT 0xE1

#define MS(ms) ((uint32_t)(ms) * 1000U)

/* Skip a test of a behavior family (REMAPPR_BEHAVIOR_HAS_*) in a build that
 * left the family out (the remappr.behavior.no_* scenarios). */
#define SKIP_WITHOUT(has)                                                      \
	do {                                                                   \
		if (!(has)) {                                                  \
			ztest_test_skip();                                     \
			return;                                                \
		}                                                              \
	} while (0)

#define CAP_MAX 256

struct cap_ctx {
	uint8_t  reports[CAP_MAX][REMAPPR_KBD_NKRO_LEN];
	uint16_t count;
};

static struct cap_ctx g_cap;
static struct remappr_pos_state g_eng_pos[REMAPPR_BEHAVIOR_POSITIONS_MAX];
static struct remappr_engine g_eng;

static void cap_cb(void *user, const struct remappr_kbd_state *state)
{
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];

	(void)user;
	remappr_kbd_build_nkro(state, nkro);

	/* Dedup consecutive identical reports. */
	if (g_cap.count > 0 &&
	    memcmp(g_cap.reports[g_cap.count - 1], nkro, sizeof(nkro)) == 0) {
		return;
	}
	if (g_cap.count < CAP_MAX) {
		memcpy(g_cap.reports[g_cap.count++], nkro, sizeof(nkro));
	}
}

static inline void eng_start(const struct remappr_keymap *km)
{
	memset(&g_cap, 0, sizeof(g_cap));
	remappr_engine_set_positions(&g_eng, g_eng_pos, REMAPPR_BEHAVIOR_POSITIONS_MAX);
	remappr_engine_init(&g_eng, km, cap_cb, NULL);
}

static inline void press(uint16_t pos, uint32_t t)
{
	remappr_engine_key(&g_eng, pos, true, t);
}

static inline void release(uint16_t pos, uint32_t t)
{
	remappr_engine_key(&g_eng, pos, false, t);
}

static inline void tick(uint32_t t)
{
	remappr_engine_tick(&g_eng, t);
}

/* Accessors over captured reports. report[0] = modifier byte. */
static inline uint16_t cap_count(void)
{
	return g_cap.count;
}

static inline uint8_t cap_mods(uint16_t i)
{
	return g_cap.reports[i][0];
}

static inline bool cap_has_key(uint16_t i, uint8_t usage)
{
	const uint8_t *bitmap = &g_cap.reports[i][1];

	return (bitmap[usage >> 3] & (1U << (usage & 0x7))) != 0;
}

/* Was `usage` ever down in any captured report? */
static inline bool cap_key_ever(uint8_t usage)
{
	for (uint16_t i = 0; i < g_cap.count; i++) {
		if (cap_has_key(i, usage)) {
			return true;
		}
	}
	return false;
}

/* Were `mods` ever asserted in any captured report? */
static inline bool cap_mods_ever(uint8_t mods)
{
	for (uint16_t i = 0; i < g_cap.count; i++) {
		if ((cap_mods(i) & mods) == mods && mods != 0) {
			return true;
		}
	}
	return false;
}

/* The final settled report (or all-zero if none). */
static inline const uint8_t *cap_last(void)
{
	static const uint8_t zero[REMAPPR_KBD_NKRO_LEN] = {0};

	return g_cap.count > 0 ? g_cap.reports[g_cap.count - 1] : zero;
}

#endif /* REMAPPR_TEST_BEHAVIOR_COMMON_H_ */
