/*
 * Remappr radio link — remembered channels + the unsynced channel hunt (split
 * out of link.c for navigability; see link_internal.h).
 *
 * A bonded node remembers the hop map it last heard and every map channel it
 * ever heard from its dongle. The dongle changes its map only when the user
 * asks, so after a reboot the remembered map is almost always right: the hunt
 * tries it first, then the known channels, then the configured seed, then the
 * rest of the band. Each candidate is still held one full hop cycle (§15).
 *
 * Pure logic; all state is in the caller-owned struct remappr_link.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_link.h>

#include "link_internal.h"

#include <string.h>

#define CHANMEM_VERSION 1U

static const uint8_t seed_default[] = REMAPPR_RADIO_CHANNEL_SEED_DEFAULT;

/* ---- stored form --------------------------------------------------------------- */

int remappr_link_chanmem_encode(const struct remappr_link_chanmem *mem,
				uint8_t *out, size_t cap)
{
	if (mem == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (cap < REMAPPR_LINK_CHANMEM_LEN) {
		return REMAPPR_RP_ENOSPC;
	}
	memset(out, 0, REMAPPR_LINK_CHANMEM_LEN);
	out[0] = CHANMEM_VERSION;
	out[1] = mem->map_gen;
	out[2] = mem->map_count;
	memcpy(&out[3], mem->map, sizeof(mem->map));
	out[3 + REMAPPR_RADIO_HOP_MAX] = mem->known_count;
	memcpy(&out[4 + REMAPPR_RADIO_HOP_MAX], mem->known, sizeof(mem->known));
	return (int)REMAPPR_LINK_CHANMEM_LEN;
}

static bool channels_ok(const uint8_t *ch, uint8_t n)
{
	for (uint8_t i = 0; i < n; i++) {
		if (ch[i] > REMAPPR_RADIO_CHANNEL_MAX) {
			return false;
		}
	}
	return true;
}

int remappr_link_chanmem_decode(const uint8_t *in, size_t len,
				struct remappr_link_chanmem *mem)
{
	if (in == NULL || mem == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (len < REMAPPR_LINK_CHANMEM_LEN) {
		return REMAPPR_RP_ETOOSHORT;
	}

	const uint8_t map_count = in[2];
	const uint8_t known_count = in[3 + REMAPPR_RADIO_HOP_MAX];
	const uint8_t *map = &in[3];
	const uint8_t *known = &in[4 + REMAPPR_RADIO_HOP_MAX];

	if (in[0] != CHANMEM_VERSION || map_count > REMAPPR_RADIO_HOP_MAX ||
	    known_count > REMAPPR_LINK_KNOWN_MAX || !channels_ok(map, map_count) ||
	    !channels_ok(known, known_count)) {
		return REMAPPR_RP_EINVAL;
	}
	memset(mem, 0, sizeof(*mem));
	mem->map_gen = in[1];
	mem->map_count = map_count;
	memcpy(mem->map, map, map_count);
	mem->known_count = known_count;
	memcpy(mem->known, known, known_count);
	return REMAPPR_RP_OK;
}

/* ---- scan list ------------------------------------------------------------------ */

static bool listed(const struct remappr_link *link, uint8_t ch)
{
	return (link->scan_listed[ch / 32U] & (1UL << (ch % 32U))) != 0U;
}

static void list_add(struct remappr_link *link, const uint8_t *ch, uint8_t n)
{
	for (uint8_t i = 0; i < n; i++) {
		if (ch[i] > REMAPPR_RADIO_CHANNEL_MAX || listed(link, ch[i]) ||
		    link->scan_list_count >= sizeof(link->scan_list)) {
			continue;
		}
		link->scan_listed[ch[i] / 32U] |= 1UL << (ch[i] % 32U);
		link->scan_list[link->scan_list_count++] = ch[i];
	}
}

void rl_scan_rebuild(struct remappr_link *link)
{
	const bool own_seed = link->cfg.chan_seed != NULL && link->cfg.chan_seed_count > 0U;
	const uint8_t *seed = own_seed ? link->cfg.chan_seed : seed_default;
	uint8_t seed_count = own_seed ? link->cfg.chan_seed_count : sizeof(seed_default);

	if (seed_count > REMAPPR_LINK_SEED_MAX) {
		seed_count = REMAPPR_LINK_SEED_MAX;
	}
	link->scan_list_count = 0U;
	memset(link->scan_listed, 0, sizeof(link->scan_listed));
	list_add(link, link->mem.map, link->mem.map_count);
	list_add(link, link->mem.known, link->mem.known_count);
	list_add(link, seed, seed_count);
}

uint8_t rl_scan_next(struct remappr_link *link)
{
	const uint16_t total = (uint16_t)link->scan_list_count + REMAPPR_RADIO_CHANNEL_MAX + 1U;

	/* The list holds fewer than the band's 101 channels, so the band pass
	 * always has a channel the list skipped: this ends. */
	for (;;) {
		const uint16_t pos = link->scan_pos;

		link->scan_pos = (uint8_t)((pos + 1U) % total);
		if (pos < link->scan_list_count) {
			return link->scan_list[pos];
		}

		const uint8_t ch = (uint8_t)(pos - link->scan_list_count);

		if (!listed(link, ch)) {
			return ch;
		}
	}
}

/* ---- remembering ---------------------------------------------------------------- */

static bool known_has(const struct remappr_link_chanmem *mem, uint8_t ch)
{
	for (uint8_t i = 0; i < mem->known_count; i++) {
		if (mem->known[i] == ch) {
			return true;
		}
	}
	return false;
}

int rl_chanmem_adopt(struct remappr_link *link)
{
	struct remappr_link_chanmem *mem = &link->mem;

	if (!link->bonded ||
	    (mem->map_count == link->map_count &&
	     memcmp(mem->map, link->map, link->map_count) == 0)) {
		return 0;
	}
	mem->map_gen = link->map_gen;
	mem->map_count = link->map_count;
	memset(mem->map, 0, sizeof(mem->map));
	memcpy(mem->map, link->map, link->map_count);
	for (uint8_t i = 0; i < link->map_count; i++) {
		if (!known_has(mem, link->map[i]) && mem->known_count < REMAPPR_LINK_KNOWN_MAX) {
			mem->known[mem->known_count++] = link->map[i];
		}
	}
	rl_scan_rebuild(link);
	return REMAPPR_LINK_ACT_CHMEM_STORE;
}

void remappr_link_set_chanmem(struct remappr_link *link,
			      const struct remappr_link_chanmem *mem)
{
	if (link == NULL || mem == NULL) {
		return;
	}
	link->mem = *mem;
	link->scan_pos = 0U;
	rl_scan_rebuild(link);
}

const struct remappr_link_chanmem *remappr_link_chanmem(const struct remappr_link *link)
{
	return (link != NULL) ? &link->mem : NULL;
}
