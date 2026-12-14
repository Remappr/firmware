/*
 * Channel map (§16). Windowed per-channel PER verdicts; the map changes only
 * through a plan (bad channels, or an explicit list) applied one slot per
 * step, each step bumping the map generation so the next beacon carries it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_proto.h>

#include <string.h>

int remappr_chanmap_init(struct remappr_chanmap *m,
			 const struct remappr_chanmap_config *cfg,
			 const uint8_t *allowed, size_t allowed_count,
			 uint8_t map_count)
{
	if (m == NULL || allowed == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (map_count < REMAPPR_RADIO_HOP_MIN ||
	    map_count > REMAPPR_RADIO_HOP_MAX ||
	    allowed_count < map_count ||
	    allowed_count > sizeof(m->pool) + REMAPPR_RADIO_HOP_MAX) {
		return REMAPPR_RP_EINVAL;
	}
	for (size_t i = 0; i < allowed_count; i++) {
		if (allowed[i] > REMAPPR_RADIO_CHANNEL_MAX) {
			return REMAPPR_RP_EINVAL;
		}
		for (size_t j = 0; j < i; j++) {
			if (allowed[j] == allowed[i]) {
				return REMAPPR_RP_EINVAL; /* duplicate */
			}
		}
	}

	memset(m, 0, sizeof(*m));
	m->cfg.window = (cfg != NULL && cfg->window != 0U)
				? cfg->window : REMAPPR_CHANMAP_WINDOW_DEFAULT;
	m->cfg.fail_pct = (cfg != NULL && cfg->fail_pct != 0U)
				? cfg->fail_pct : REMAPPR_CHANMAP_FAIL_PCT_DEFAULT;
	memcpy(m->map, allowed, map_count);
	m->count = map_count;
	m->pool_count = (uint8_t)(allowed_count - map_count);
	memcpy(m->pool, &allowed[map_count], m->pool_count);
	memset(m->last_fail_pct, REMAPPR_CHANMAP_NO_VERDICT, sizeof(m->last_fail_pct));
	return REMAPPR_RP_OK;
}

uint8_t remappr_chanmap_channel_for(const struct remappr_chanmap *m,
				    uint32_t period_index)
{
	return m->map[period_index % m->count];
}

static int map_slot_of(const struct remappr_chanmap *m, uint8_t channel)
{
	for (uint8_t i = 0; i < m->count; i++) {
		if (m->map[i] == channel) {
			return i;
		}
	}
	return -1;
}

bool remappr_chanmap_record(struct remappr_chanmap *m, uint8_t channel, bool ok)
{
	int slot = map_slot_of(m, channel);

	if (slot < 0) {
		return false; /* stale result from a swapped-out channel */
	}

	struct remappr_chan_stats *s = &m->stats[slot];

	if (ok) {
		s->ok++;
	} else {
		s->fail++;
	}

	uint32_t total = (uint32_t)s->ok + s->fail;

	if (total < m->cfg.window) {
		return false;
	}

	/* Window full — verdict time. Reset the window either way so a
	 * channel is judged on recent traffic, not its lifetime average
	 * (Wi-Fi comes and goes). */
	uint32_t fail_pct = (s->fail * 100U) / total;

	s->ok = 0U;
	s->fail = 0U;
	m->last_fail_pct[slot] = (uint8_t)fail_pct;
	return fail_pct > m->cfg.fail_pct;
}

static int pool_slot_of(const struct remappr_chanmap *m, uint8_t channel)
{
	for (uint8_t i = 0; i < m->pool_count; i++) {
		if (m->pool[i] == channel) {
			return i;
		}
	}
	return -1;
}

static bool in_list(const uint8_t *list, size_t n, uint8_t channel)
{
	for (size_t i = 0; i < n; i++) {
		if (list[i] == channel) {
			return true;
		}
	}
	return false;
}

/* Open a plan whose target is @p planned slots away from the map. */
static int plan_open(struct remappr_chanmap *m, int planned)
{
	m->plan_active = planned > 0;
	return planned;
}

int remappr_chanmap_plan_bad(struct remappr_chanmap *m)
{
	if (m == NULL || m->plan_active) {
		return REMAPPR_RP_EINVAL;
	}
	memcpy(m->target, m->map, m->count);

	uint8_t next = 0U; /* pool candidates are taken best (front) first */
	int planned = 0;

	for (uint8_t slot = 0; slot < m->count && next < m->pool_count; slot++) {
		uint8_t pct = m->last_fail_pct[slot];

		if (pct == REMAPPR_CHANMAP_NO_VERDICT || pct <= m->cfg.fail_pct) {
			continue;
		}
		m->target[slot] = m->pool[next++];
		planned++;
	}
	return plan_open(m, planned);
}

/* Every channel of @p list is a map or pool channel, once. */
static bool list_valid(const struct remappr_chanmap *m, const uint8_t *list, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (in_list(list, i, list[i]) ||
		    (map_slot_of(m, list[i]) < 0 && pool_slot_of(m, list[i]) < 0)) {
			return false;
		}
	}
	return true;
}

int remappr_chanmap_plan_list(struct remappr_chanmap *m, const uint8_t *list,
			      size_t n)
{
	if (m == NULL || list == NULL || m->plan_active || n != m->count ||
	    !list_valid(m, list, n)) {
		return REMAPPR_RP_EINVAL;
	}
	memcpy(m->target, m->map, m->count);

	int planned = 0;
	size_t next = 0U;

	for (uint8_t slot = 0; slot < m->count; slot++) {
		if (in_list(list, n, m->map[slot])) {
			continue; /* kept channels keep their slot */
		}
		while (map_slot_of(m, list[next]) >= 0) {
			next++; /* already in the map: not a newcomer */
		}
		m->target[slot] = list[next++];
		planned++;
	}
	return plan_open(m, planned);
}

bool remappr_chanmap_plan_step(struct remappr_chanmap *m)
{
	if (m == NULL || !m->plan_active) {
		return false;
	}
	for (uint8_t slot = 0; slot < m->count; slot++) {
		int at = pool_slot_of(m, m->target[slot]);

		if (m->target[slot] == m->map[slot] || at < 0) {
			continue;
		}
		/* New channel out of the pool, the old one to its back (it may
		 * recover — Wi-Fi moves). */
		memmove(&m->pool[at], &m->pool[at + 1],
			(size_t)(m->pool_count - 1U - (uint8_t)at));
		m->pool[m->pool_count - 1U] = m->map[slot];
		m->map[slot] = m->target[slot];
		m->stats[slot] = (struct remappr_chan_stats){0};
		m->last_fail_pct[slot] = REMAPPR_CHANMAP_NO_VERDICT;
		m->map_gen++;
		return true;
	}
	m->plan_active = false;
	return false;
}

/* Mark @p n channels of @p list in @p seen; false on a repeat or a channel
 * that is neither in the map nor the pool now. */
static bool mark_channels(const struct remappr_chanmap *m, uint32_t *seen,
			  const uint8_t *list, uint8_t n)
{
	for (uint8_t i = 0; i < n; i++) {
		uint8_t ch = list[i];

		if (ch > REMAPPR_RADIO_CHANNEL_MAX || (seen[ch / 32U] & (1UL << (ch % 32U))) != 0U ||
		    (map_slot_of(m, ch) < 0 && pool_slot_of(m, ch) < 0)) {
			return false;
		}
		seen[ch / 32U] |= 1UL << (ch % 32U);
	}
	return true;
}

/* @p a (na) and @p b (nb) hold exactly the channels of the map + pool now. */
static bool same_channels(const struct remappr_chanmap *m, const uint8_t *a,
			  uint8_t na, const uint8_t *b, uint8_t nb)
{
	uint32_t seen[(REMAPPR_RADIO_CHANNEL_MAX / 32U) + 1U] = {0};

	return (size_t)na + nb == (size_t)m->count + m->pool_count &&
	       mark_channels(m, seen, a, na) && mark_channels(m, seen, b, nb);
}

int remappr_chanmap_restore(struct remappr_chanmap *m, const uint8_t *map,
			    uint8_t count, uint8_t map_gen,
			    const uint8_t *pool, uint8_t pool_count)
{
	if (m == NULL || map == NULL || (pool == NULL && pool_count > 0U) ||
	    count != m->count || m->plan_active ||
	    !same_channels(m, map, count, pool, pool_count)) {
		return REMAPPR_RP_EINVAL;
	}
	memcpy(m->map, map, count);
	memcpy(m->pool, pool, pool_count);
	m->map_gen = map_gen;
	memset(m->stats, 0, sizeof(m->stats));
	memset(m->last_fail_pct, REMAPPR_CHANMAP_NO_VERDICT, sizeof(m->last_fail_pct));
	return REMAPPR_RP_OK;
}

void remappr_chanmap_fill_beacon(const struct remappr_chanmap *m,
				 struct remappr_radio_beacon *b)
{
	memset(b->channels, 0, sizeof(b->channels));
	memcpy(b->channels, m->map, m->count);
	b->ch_count = m->count;
	b->map_gen = m->map_gen;
}
