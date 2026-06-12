/*
 * Channel map + hop-on-failure (§16). Windowed per-channel PER; a channel
 * that fails its window is swapped for the best pool candidate and the
 * map generation bumps so the next beacon carries the update. Modelled on
 * Nordic Gazell's channel algorithm, reimplemented for the ESB link layer.
 *
 * SPDX-License-Identifier: Apache-2.0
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

	if (fail_pct <= m->cfg.fail_pct || m->pool_count == 0U) {
		return false;
	}

	/* Swap: best pool candidate in, failed channel to the BACK of the
	 * pool (it may recover). */
	uint8_t replacement = m->pool[0];

	memmove(&m->pool[0], &m->pool[1], (size_t)m->pool_count - 1U);
	m->pool[m->pool_count - 1U] = m->map[slot];
	m->map[slot] = replacement;
	m->map_gen++;
	return true;
}

void remappr_chanmap_fill_beacon(const struct remappr_chanmap *m,
				 struct remappr_radio_beacon *b)
{
	memset(b->channels, 0, sizeof(b->channels));
	memcpy(b->channels, m->map, m->count);
	b->ch_count = m->count;
	b->map_gen = m->map_gen;
}
