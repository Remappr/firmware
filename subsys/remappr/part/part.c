// Pattern check: no GoF pattern (-) — rejected — a registry walk plus settle/apply steps over the adapters' tables; the Adapter is the api struct in part_registry.h.
/*
 * Remappr part subsystem — the registry, settling, the config's TBL_PART and
 * the personality's settings (docs/plans/sensor-settings-plan.md §4, §4b, §6;
 * docs/protocols/part-wire-v1.md).
 *
 * What a setting holds on each channel, lowest first: the hardware's value at
 * settle, the board's remappr,setting-defaults and remappr,channel-defaults
 * (together: its default), the active config's TBL_PART entry, a live
 * SET_SETTING until the next COMMIT. A setting that is not PER_CHANNEL lives
 * on channel 0 only.
 * PERSONALITY settings (a mouse's RESOLUTION, a matrix's scan timing) belong
 * to the personality alone: no entry and no live value. Their value at settle
 * is still kept as their default, so the personality can go back to it
 * (remappr_part_reset).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/config_blob.h>
#include <remappr/part_registry.h>
#include <remappr/side_parts.h>

#if defined(CONFIG_REMAPPR_MODULE_MGR)
#include <remappr/module_mgr.h>
#endif

#include "part_internal.h"

LOG_MODULE_REGISTER(remappr_part, CONFIG_REMAPPR_PART_LOG_LEVEL);

/* The section the linker builds from every REMAPPR_PART_DEFINE. */
extern const struct remappr_part _remappr_part_list_start[];
extern const struct remappr_part _remappr_part_list_end[];

K_MUTEX_DEFINE(part_lock);

/* The active config's entries (none = every setting on its default), and the
 * entries an older personality table still names, under them. */
static struct remappr_part_entry active[CONFIG_REMAPPR_PART_ENTRIES_MAX];
static uint16_t active_count;
static struct remappr_part_entry legacy[CONFIG_REMAPPR_PART_ENTRIES_MAX];
static uint16_t legacy_count;

/* Settle retries (part_lock): quick while sensors power up, then backing off
 * (CONFIG_REMAPPR_PART_SETTLE_*), until they are spent or a new config comes. */
static void settle_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(settle_work, settle_handler);
static uint16_t settle_tries;
static bool started;

#if IS_ENABLED(CONFIG_REMAPPR_SIDE_PARTS)
/* §5.2 (D7 part 4): a part gated to the other side has no index at all, so the
 * list, the settle retries and every other walk skip it. */
uint8_t remappr_part_count(void)
{
	size_t n = 0;

	for (const struct remappr_part *p = _remappr_part_list_start; p < _remappr_part_list_end;
	     p++) {
		n += remappr_side_parts_absent(p->dev) ? 0U : 1U;
	}
	return (uint8_t)MIN(n, (size_t)UINT8_MAX);
}

const struct remappr_part *remappr_part_at(uint8_t index)
{
	for (const struct remappr_part *p = _remappr_part_list_start; p < _remappr_part_list_end;
	     p++) {
		if (remappr_side_parts_absent(p->dev)) {
			continue;
		}
		if (index == 0U) {
			return p;
		}
		index--;
	}
	return NULL;
}
#else
uint8_t remappr_part_count(void)
{
	/* A part index is one byte on the wire. */
	const size_t n = (size_t)(_remappr_part_list_end - _remappr_part_list_start);

	return (uint8_t)MIN(n, (size_t)UINT8_MAX);
}

const struct remappr_part *remappr_part_at(uint8_t index)
{
	return (index < remappr_part_count()) ? &_remappr_part_list_start[index] : NULL;
}
#endif

/* Part @p i of the view above (only the side-gated build filters it). */
#if IS_ENABLED(CONFIG_REMAPPR_SIDE_PARTS)
#define PART(i) remappr_part_at(i)
#else
#define PART(i) (&_remappr_part_list_start[i])
#endif

int remappr_part_find(uint8_t cls, uint8_t id)
{
	return remappr_part_find_next(0U, cls, id);
}

int remappr_part_find_next(uint8_t from, uint8_t cls, uint8_t id)
{
	for (uint8_t i = from; i < remappr_part_count(); i++) {
		const struct remappr_part_desc *d = PART(i)->desc;

		if (d->cls == cls && remappr_part_setting_find(d, id) != NULL) {
			return i;
		}
	}
	return -ENOENT;
}

int remappr_part_index_of(const void *dev)
{
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		if (PART(i)->dev == dev) {
			return i;
		}
	}
	return -ENOENT;
}

int remappr_part_class_rank(const void *dev, uint8_t cls)
{
	int rank = 0;

	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		const struct remappr_part *part = PART(i);

		if (part->desc->cls != cls) {
			continue;
		}
		if (part->dev == dev) {
			return rank;
		}
		rank++;
	}
	return -ENOENT;
}

uint8_t remappr_part_class_count(uint8_t cls)
{
	uint8_t n = 0U;

	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		if (PART(i)->desc->cls == cls) {
			n++;
		}
	}
	return n;
}

static bool is_personality(const struct remappr_part_setting *s)
{
	return (s->flags & REMAPPR_PART_FLAG_PERSONALITY) != 0U;
}

uint8_t part_setting_channels(const struct remappr_part_desc *desc,
			      const struct remappr_part_setting *s)
{
	if (!remappr_part_per_channel(s)) {
		return 1U;
	}
	return MIN(remappr_part_channels(desc), (uint8_t)CONFIG_REMAPPR_PART_CHANNELS_MAX);
}

/* Set @p s on channel @p ch of @p part: snapped, and skipped when it already
 * holds it. */
static int put(const struct remappr_part *part, uint8_t ch,
	       const struct remappr_part_setting *s, int32_t value, int32_t *applied)
{
	int32_t now = 0;
	const int32_t want = remappr_part_value_snap(s, value);

	if (part->api->get(part->dev, ch, s->id, &now) == 0 && now == want) {
		*applied = now;
		return 0;
	}
	return part->api->set(part->dev, ch, s->id, want, applied);
}

/* Settings this image tracks for a part: the per-part state holds
 * CONFIG_REMAPPR_PART_SETTINGS_MAX of them. A descriptor listing more would
 * index past it; the extra settings are left untracked (logged at start). */
static uint8_t part_settings_used(const struct remappr_part_desc *d)
{
	return MIN(d->setting_count, (uint8_t)CONFIG_REMAPPR_PART_SETTINGS_MAX);
}

/* Read every setting's value on every channel as its default, but a
 * personality setting the personality already set: what it holds now is not
 * the board's. */
static int capture_defaults(uint8_t i)
{
	const struct remappr_part *part = remappr_part_at(i);
	const struct remappr_part_desc *d = part->desc;
	struct remappr_part_slot *st = part_state(i);

	memset(st->known, 0, sizeof(st->known));
	for (uint8_t pos = 0; pos < part_settings_used(d); pos++) {
		const struct remappr_part_setting *s = &d->settings[pos];

		if ((st->early & BIT(pos)) != 0U) {
			continue;
		}
		for (uint8_t ch = 0; ch < part_setting_channels(d, s); ch++) {
			const int err = part->api->get(part->dev, ch, s->id, &st->dflt[ch][pos]);

			if (err != 0) {
				return err;
			}
			st->known[ch] |= BIT(pos);
		}
	}
	return 0;
}

/* One board default: setting @p id to @p value on channel @p ch, or on every
 * channel when @p ch is REMAPPR_PART_CH_ALL. A setting the adapter does not
 * list, a value out of range or a channel it does not have is a board-build
 * mistake: logged. */
static void board_default(uint8_t i, uint8_t ch, uint8_t id, int32_t value)
{
	const struct remappr_part *part = remappr_part_at(i);
	const int pos = remappr_part_setting_index(part->desc, id);
	const struct remappr_part_setting *s = (pos < 0) ? NULL : &part->desc->settings[pos];
	const uint8_t n = (s == NULL) ? 0U : part_setting_channels(part->desc, s);

	if (s == NULL || is_personality(s) || remappr_part_value_check(s, value) != 0 ||
	    (ch != REMAPPR_PART_CH_ALL && ch >= n)) {
		LOG_WRN("%s: board default 0x%02x = %d refused", part->desc->name, id, value);
		return;
	}
	for (uint8_t c = 0; c < n; c++) {
		if (ch != REMAPPR_PART_CH_ALL && c != ch) {
			continue;
		}
		if (put(part, c, s, value, &part_state(i)->dflt[c][pos]) != 0) {
			LOG_WRN("%s: board default 0x%02x not set", part->desc->name, id);
		}
	}
}

/* The board's remappr,setting-defaults (every channel), then its
 * remappr,channel-defaults (one channel each), over the hardware's values. */
static void apply_board_defaults(uint8_t i)
{
	const struct remappr_part *part = remappr_part_at(i);

	for (uint8_t k = 0; k + 1U < part->default_count; k += 2U) {
		board_default(i, REMAPPR_PART_CH_ALL, (uint8_t)part->defaults[k],
			      part->defaults[k + 1U]);
	}
	for (uint8_t k = 0; k + 2U < part->ch_default_count; k += 3U) {
		board_default(i, (uint8_t)part->ch_defaults[k], (uint8_t)part->ch_defaults[k + 1U],
			      part->ch_defaults[k + 2U]);
	}
}

/* Does part @p i hold a result of procedure @p proc on channel @p ch? */
static bool has_result(uint8_t i, uint8_t ch, uint8_t proc)
{
	const struct remappr_part *part = remappr_part_at(i);

	return part->api->has_result != NULL && part->api->has_result(part->dev, ch, proc);
}

/* The entry of @p list for setting @p id of part @p i on channel @p ch. */
static const struct remappr_part_entry *entry_of(const struct remappr_part_entry *list,
						 uint16_t n, uint8_t i, uint8_t ch, uint8_t id)
{
	const struct remappr_part_entry *found = NULL;

	for (uint16_t k = 0; k < n; k++) {
		if (list[k].sensor == i && list[k].id == id && list[k].ch == ch) {
			found = &list[k];
		}
	}
	return found;
}

/* The active config's value for the setting at @p pos of part @p i on channel
 * @p ch, else an older table's, else its default; a gated option without its
 * procedure's result is the default too. */
static int32_t wanted(uint8_t i, uint8_t ch, uint8_t pos)
{
	const struct remappr_part *part = remappr_part_at(i);
	const struct remappr_part_setting *s = &part->desc->settings[pos];
	const struct remappr_part_entry *e = entry_of(active, active_count, i, ch, s->id);
	int32_t value = part_state(i)->dflt[ch][pos];

	if (e == NULL) {
		e = entry_of(legacy, legacy_count, i, ch, s->id);
	}
	if (e != NULL && remappr_part_value_check(s, e->value) == 0) {
		value = e->value;
	}
	if (remappr_part_value_gated(s, value) && !has_result(i, ch, s->procedure)) {
		LOG_WRN("%s: 0x%02x = %d needs a procedure first; default kept",
			part->desc->name, s->id, value);
		return part_state(i)->dflt[ch][pos];
	}
	return value;
}

/* Every setting of part @p i to what the active config says. Lock held. */
static void apply_active(uint8_t i)
{
	const struct remappr_part *part = remappr_part_at(i);
	const struct remappr_part_desc *d = part->desc;

	memset(part_state(i)->live, 0, sizeof(part_state(i)->live));
	for (uint8_t pos = 0; pos < part_settings_used(d); pos++) {
		const struct remappr_part_setting *s = &d->settings[pos];

		if (is_personality(s)) {
			continue;
		}
		for (uint8_t ch = 0; ch < part_setting_channels(d, s); ch++) {
			int32_t applied = 0;

			if (put(part, ch, s, wanted(i, ch, pos), &applied) != 0) {
				LOG_WRN("%s: 0x%02x ch %u not applied", d->name, s->id, ch);
			}
		}
	}
}

int part_settle(uint8_t i)
{
	const struct remappr_part *part = remappr_part_at(i);
	struct remappr_part_slot *st = part_state(i);

	if (st->settled) {
		return 0;
	}
	if (!part->api->ready(part->dev) || capture_defaults(i) != 0) {
		return -EAGAIN;
	}
	apply_board_defaults(i);
	st->settled = true;
	apply_active(i);
	LOG_INF("%s: settled (%u settings)", part->desc->name, part->desc->setting_count);
	return 0;
}

/* Setting @p s on channel @p ch back to its default when it holds a gated
 * option whose result is gone. */
static void drop_if_ungated(uint8_t i, uint8_t ch, uint8_t pos)
{
	const struct remappr_part *part = remappr_part_at(i);
	const struct remappr_part_setting *s = &part->desc->settings[pos];
	int32_t now = 0;
	int32_t applied = 0;

	if (part->api->get(part->dev, ch, s->id, &now) != 0 ||
	    !remappr_part_value_gated(s, now) || has_result(i, ch, s->procedure)) {
		return;
	}
	(void)put(part, ch, s, part_state(i)->dflt[ch][pos], &applied);
	part_state(i)->live[ch] &= ~BIT(pos);
}

void part_drop_ungated(uint8_t i)
{
	const struct remappr_part_desc *d = remappr_part_at(i)->desc;

	for (uint8_t pos = 0; pos < part_settings_used(d); pos++) {
		for (uint8_t ch = 0; ch < part_setting_channels(d, &d->settings[pos]); ch++) {
			drop_if_ungated(i, ch, pos);
		}
	}
}

/* Try every part not settled yet (lock held). @return true while one waits. */
static bool settle_pending(void)
{
	bool waiting = false;

	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		waiting |= (part_settle(i) != 0);
	}
	return waiting;
}

/* The wait after @p tries settle tries: the quick period while sensors power
 * up, then doubling from the slow period up to the longest. */
static uint32_t settle_delay_ms(uint16_t tries)
{
	if (tries <= CONFIG_REMAPPR_PART_SETTLE_FAST_TRIES) {
		return CONFIG_REMAPPR_PART_SETTLE_FAST_MS;
	}

	const uint32_t doublings = MIN((uint32_t)tries - CONFIG_REMAPPR_PART_SETTLE_FAST_TRIES - 1U,
				       16U);
	const uint64_t ms = (uint64_t)CONFIG_REMAPPR_PART_SETTLE_SLOW_MS << doublings;

	return (uint32_t)MIN(ms, (uint64_t)CONFIG_REMAPPR_PART_SETTLE_MAX_MS);
}

/* Say once which parts never came up, as the retries end (lock held). */
static void settle_give_up(void)
{
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		if (!part_state(i)->settled) {
			LOG_WRN("%s: not ready after %u tries; tried again on the next config",
				remappr_part_at(i)->desc->name, settle_tries);
		}
	}
}

/* One settle pass (lock held). @return the wait before the next, 0 = none. */
static uint32_t settle_pass(void)
{
	if (!settle_pending()) {
		return 0U;
	}
	settle_tries = (settle_tries < UINT16_MAX) ? settle_tries + 1U : settle_tries;
	if (CONFIG_REMAPPR_PART_SETTLE_TRIES_MAX != 0 &&
	    settle_tries >= CONFIG_REMAPPR_PART_SETTLE_TRIES_MAX) {
		settle_give_up();
		return 0U;
	}
	return settle_delay_ms(settle_tries);
}

static void settle_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	k_mutex_lock(&part_lock, K_FOREVER);

	const uint32_t delay_ms = settle_pass();

	k_mutex_unlock(&part_lock);
	if (delay_ms != 0U) {
		(void)k_work_reschedule(&settle_work, K_MSEC(delay_ms));
	}
}

int remappr_part_start(void)
{
	if (started) {
		return 0;
	}
	started = true;
	if (_remappr_part_list_end - _remappr_part_list_start > UINT8_MAX) {
		LOG_WRN("more than %u parts; the rest are unused", UINT8_MAX);
	}
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		const struct remappr_part_desc *d = remappr_part_at(i)->desc;

		if (d->setting_count > CONFIG_REMAPPR_PART_SETTINGS_MAX) {
			LOG_ERR("%s: %u settings, only %d tracked; raise "
				"CONFIG_REMAPPR_PART_SETTINGS_MAX", d->name, d->setting_count,
				CONFIG_REMAPPR_PART_SETTINGS_MAX);
		}
	}
	part_store_load();
	/* Settle what is ready now, so the personality's first apply after start
	 * finds its parts settled; the rest retry on the work queue. */
	settle_handler(&settle_work.work);
	return 0;
}

int remappr_part_power(enum remappr_power_level level)
{
	int first = 0;

	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		const struct remappr_part *p = remappr_part_at(i);
		int err = (p->api->power != NULL) ? p->api->power(p->dev, level) : 0;

		if (err != 0) {
			LOG_WRN("%s: power level %d refused (%d)", p->desc->name, level, err);
			first = (first != 0) ? first : err;
		}
	}
	return first;
}

bool remappr_part_has_wake_input(const struct remappr_part *p)
{
	for (uint8_t i = 0; i < p->desc->io_count; i++) {
		if ((p->desc->io[i].flags & REMAPPR_PART_IO_F_WAKE) != 0U) {
			return true;
		}
	}
	return false;
}

int remappr_part_set(uint8_t index, uint8_t id, int32_t value, int32_t *applied)
{
	const struct remappr_part *part = remappr_part_at(index);
	const struct remappr_part_setting *s =
		(part == NULL) ? NULL : remappr_part_setting_find(part->desc, id);

	if (s == NULL) {
		return -ENOENT;
	}
	if (remappr_part_value_check(s, remappr_part_value_snap(s, value)) != 0) {
		return -EINVAL;
	}
	k_mutex_lock(&part_lock, K_FOREVER);
	if (!part_state(index)->settled) {
		part_state(index)->early |=
			BIT(remappr_part_setting_index(part->desc, id));
	}

	const int err = put(part, 0U, s, value, applied);

	k_mutex_unlock(&part_lock);
	return err;
}

int remappr_part_reset(uint8_t index, uint8_t id, int32_t *applied)
{
	const struct remappr_part *part = remappr_part_at(index);
	const int pos = (part == NULL) ? -ENOENT : remappr_part_setting_index(part->desc, id);
	int err;

	if (pos < 0) {
		return -ENOENT;
	}
	k_mutex_lock(&part_lock, K_FOREVER);
	if (part_settle(index) != 0) {
		err = -EAGAIN;
	} else if ((part_state(index)->known[0] & BIT(pos)) == 0U) {
		err = -ENODATA;
	} else {
		err = put(part, 0U, &part->desc->settings[pos], part_state(index)->dflt[0][pos],
			  applied);
	}
	k_mutex_unlock(&part_lock);
	return err;
}

void remappr_part_legacy_set(const struct remappr_part_entry *entries, uint16_t count)
{
	k_mutex_lock(&part_lock, K_FOREVER);
	legacy_count = (entries == NULL) ? 0U : MIN(count, (uint16_t)ARRAY_SIZE(legacy));
	if (legacy_count > 0U) {
		memcpy(legacy, entries, legacy_count * sizeof(legacy[0]));
	}
	k_mutex_unlock(&part_lock);
}

void remappr_part_result_save(uint8_t index, uint8_t ch, uint8_t proc)
{
	if (remappr_part_at(index) == NULL) {
		return;
	}
	k_mutex_lock(&part_lock, K_FOREVER);
	part_store_save(index, ch, proc);
	k_mutex_unlock(&part_lock);
}

#if defined(CONFIG_REMAPPR_CONFIG_BLOB)
/* The descriptor of the part at @p index (< remappr_part_count()). */
static const struct remappr_part_desc *desc_at(const void *ctx, uint8_t index)
{
	ARG_UNUSED(ctx);
	return PART(index)->desc;
}

int remappr_part_config_check(const uint8_t *blob, size_t len)
{
	static struct remappr_part_entry scratch[CONFIG_REMAPPR_PART_ENTRIES_MAX];
	uint16_t n = 0;

	k_mutex_lock(&part_lock, K_FOREVER);

	int rc = remappr_config_decode_sensor(blob, len, scratch, ARRAY_SIZE(scratch), &n);

	if (rc == REMAPPR_CONFIG_OK) {
		rc = remappr_part_entries_check_at(scratch, n, desc_at, NULL, remappr_part_count());
	}
	k_mutex_unlock(&part_lock);
	return rc;
}

/* A new config while a part is still not settled: the retries start over from
 * the quick period, even after they were spent (lock held). */
static void settle_restart(void)
{
	if (!started) {
		return; /* remappr_part_start() runs the first pass */
	}
	settle_tries = 0U;
	(void)k_work_reschedule(&settle_work, K_NO_WAIT);
}

#if IS_ENABLED(CONFIG_REMAPPR_SIDE_PARTS)
void remappr_part_resettle(void)
{
	k_mutex_lock(&part_lock, K_FOREVER);
	settle_restart();
	k_mutex_unlock(&part_lock);
}
#endif

int remappr_part_config_apply(const uint8_t *blob, size_t len)
{
	uint16_t n = 0;
	int rc = REMAPPR_CONFIG_OK;
	bool unsettled = false;

	k_mutex_lock(&part_lock, K_FOREVER);
	if (blob != NULL) {
		rc = remappr_config_decode_sensor(blob, len, active, ARRAY_SIZE(active), &n);
	}
	active_count = (rc == REMAPPR_CONFIG_OK) ? n : 0U;
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		memset(part_state(i)->live, 0, sizeof(part_state(i)->live));
		unsettled = unsettled || !part_state(i)->settled;
		if (part_state(i)->settled) {
			apply_active(i);
		}
	}
	if (unsettled) {
		settle_restart();
	}
	k_mutex_unlock(&part_lock);
	return rc;
}
#endif /* CONFIG_REMAPPR_CONFIG_BLOB */

#if defined(CONFIG_REMAPPR_MODULE_MGR)
/* On the unified boot path the module manager starts the subsystem; an image
 * without it (the mouse) starts it from its device-config service. The
 * adapters are what bring the subsystem into an image, so it needs no
 * capability of its own. */
REMAPPR_MODULE_DEFINE(remappr_part_module, .name = "part",
		      .priority_class = REMAPPR_MODULE_P0, .start = remappr_part_start);
#endif
