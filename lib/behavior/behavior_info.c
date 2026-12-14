/*
 * GET_BEHAVIORS body: the built behaviors (generated table) and what the active
 * keymap uses. See lib/behavior/include/remappr/behavior_info.h for the wire layout.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <stdbool.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include <remappr/behavior_info.h>

#define ID_COUNT 128U

struct info {
	uint8_t id;
	uint8_t requires;
#if defined(CONFIG_REMAPPR_BEHAVIOR_NAMES)
	const char *name;
#endif
};

#if defined(CONFIG_REMAPPR_BEHAVIOR_NAMES)
#define BH_NAME(n) n
#else
#define BH_NAME(n)
#endif

/* Each built behavior in ID order. */
static const struct info built[] = {
#include <remappr/behavior_info.gen.inc>
};

static void mark(struct remappr_behavior_usage *u, uint8_t type)
{
	if (type < ID_COUNT) {
		u->used[type / 8U] |= (uint8_t)(1U << (type % 8U));
	}
}

void remappr_behavior_usage_scan(const struct remappr_keymap *km,
				 struct remappr_behavior_usage *u)
{
	uint32_t inert = 0U;

	memset(u, 0, sizeof(*u));
	if (km == NULL) {
		return;
	}
	for (uint32_t i = 0; i < (uint32_t)km->num_layers * km->num_positions; i++) {
		mark(u, km->cells[i].type);
		inert += remappr_behavior_type_present(km->cells[i].type) ? 0U : 1U;
	}
	for (uint16_t i = 0; i < km->num_subs; i++) {
		mark(u, km->subs[i].type);
	}
	u->inert_cells = (inert > UINT16_MAX) ? UINT16_MAX : (uint16_t)inert;
}

static size_t put_entry(uint8_t *p, size_t room, uint8_t id, const struct info *in,
			bool used)
{
	const char *name = "";
#if defined(CONFIG_REMAPPR_BEHAVIOR_NAMES)
	name = (in != NULL) ? in->name : "";
#endif
	const size_t name_len = strlen(name);
	const size_t len = REMAPPR_BEHAVIOR_LIST_ENTRY_LEN + name_len;
	const uint8_t missing =
		(uint8_t)(remappr_behavior_requires(id) & ~REMAPPR_BEHAVIOR_OUTPUTS);

	if (len > room) {
		return 0U;
	}
	p[0] = id;
	p[1] = (uint8_t)((in != NULL ? REMAPPR_BEHAVIOR_LIST_BUILT : 0U) |
			 (used ? REMAPPR_BEHAVIOR_LIST_USED : 0U) |
			 (missing != 0U ? REMAPPR_BEHAVIOR_LIST_MISSING : 0U));
	p[2] = missing;
	p[3] = (uint8_t)name_len;
	memcpy(&p[4], name, name_len);
	return len;
}

int remappr_behavior_list(const struct remappr_behavior_usage *u, uint8_t start,
			  uint8_t *buf, size_t cap)
{
	size_t len = REMAPPR_BEHAVIOR_LIST_HDR_LEN;
	size_t next = 0U; /* into built[] */
	unsigned int total = 0U;
	unsigned int count = 0U;
	bool full = false;

	if (cap < REMAPPR_BEHAVIOR_LIST_HDR_LEN) {
		return -1;
	}
	for (unsigned int id = 0U; id < ID_COUNT; id++) {
		const struct info *in = NULL;
		const bool used = (u->used[id / 8U] & (1U << (id % 8U))) != 0U;

		if (next < ARRAY_SIZE(built) && built[next].id == id) {
			in = &built[next++];
		}
		/* A behavior the image lacks is listed only when the keymap uses it. */
		if (in == NULL && (!used || remappr_behavior_type_present((uint8_t)id))) {
			continue;
		}
		if (total++ < start || full) {
			continue;
		}
		const size_t n = put_entry(&buf[len], cap - len, (uint8_t)id, in, used);

		full = (n == 0U);
		len += n;
		count += (n != 0U) ? 1U : 0U;
	}
	if (full && count == 0U) {
		return -1; /* not even one entry fits */
	}
	buf[0] = (uint8_t)total;
	buf[1] = start;
	buf[2] = (uint8_t)count;
	buf[3] = (uint8_t)(u->inert_cells & 0xFFU);
	buf[4] = (uint8_t)(u->inert_cells >> 8);
	return (int)len;
}
