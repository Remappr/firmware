// Pattern check: no GoF pattern (-) — rejected — settings load/save of opaque per-unit blobs, keyed by a stable part id, channel and procedure.
/*
 * Remappr part subsystem — procedure results kept per unit (sensor-settings
 * plan §2): a finished lift calibration belongs to this sensor on this
 * surface, never to a config, so it lives in the settings store as the
 * adapter exported it and goes back to the adapter at start. Without
 * CONFIG_SETTINGS a result lasts until the unit restarts.
 *
 * Key: remappr/part/<part id>/<channel>/<procedure id>. The part id is the
 * part's class, model and how many earlier parts share both ("1-3395-0"), not
 * its index: an index moves whenever a part is added in front of it (a
 * battery part listed first), and a result keyed by it was lost to its part.
 *
 * Older keys move once: remappr/part/<index>/<channel>/<procedure> and, from
 * before channels, remappr/sensor/<index>/<procedure> (channel 0). Such a
 * result goes to the part at that index if it has the procedure, else to the
 * one part that has it. A result no part here can take stays where it is: one
 * flash store may serve several images (a DK that is a mouse or a joystick),
 * and the other image's part takes it. A result already stored under the
 * part id wins over an older key; the older one is then dropped when its index
 * is that part's, else kept (it may be another image's). An older key whose
 * value cannot be read stays too.
 *
 * Once a start finds no older key left, it stores remappr/part/moved and
 * later starts skip the two passes over the older keys. That is the first
 * start after the last one moved, or the first start of all on a unit that
 * never had any. A unit taken back to firmware from before the part id
 * keys writes index keys again, and this firmware does not look for them.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "part_internal.h"

LOG_MODULE_DECLARE(remappr_part);

#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

#define SUBTREE     "remappr/part"
#define OLD_SUBTREE "remappr/sensor" /* before channels: <index>/<procedure> */
#define ID_LEN      sizeof("255-ffff-255")
#define KEY_LEN     sizeof(SUBTREE "/255-ffff-255/255/255")
#define IDX_KEY_LEN sizeof(SUBTREE "/255/255/255")
#define OLD_KEY_LEN sizeof(OLD_SUBTREE "/255/255")
/* No older key is left (written once, read in pass 1). */
#define MOVED_NAME  "moved"
#define MOVED_KEY   SUBTREE "/" MOVED_NAME
/* Results restored this boot, so an older key never overwrites a newer one. */
#define LOADED_MAX  32U

struct loaded_result {
	uint8_t part;
	uint8_t ch;
	uint8_t proc;
};
static struct loaded_result loaded[LOADED_MAX];
static uint8_t loaded_count;
/* This start's passes: the marker was read; older keys still stored. */
static bool moved_marked;
static bool old_kept;

/* Part @p i's stable id: class, model and its ordinal among earlier parts of
 * the same class and model. */
static void id_of(char *out, uint8_t i)
{
	const struct remappr_part_desc *d = remappr_part_at(i)->desc;
	uint8_t n = 0U;

	for (uint8_t k = 0U; k < i; k++) {
		const struct remappr_part_desc *o = remappr_part_at(k)->desc;

		if (o->cls == d->cls && o->model_id == d->model_id) {
			n++;
		}
	}
	snprintf(out, ID_LEN, "%u-%x-%u", d->cls, d->model_id, n);
}

static void key_of(char *key, uint8_t i, uint8_t ch, uint8_t proc)
{
	char id[ID_LEN];

	id_of(id, i);
	snprintf(key, KEY_LEN, SUBTREE "/%s/%u/%u", id, ch, proc);
}

/* The index of the part whose id is the @p len bytes at @p id, or -1. */
static int index_of(const char *id, size_t len)
{
	char at[ID_LEN];

	for (uint8_t i = 0U; i < remappr_part_count(); i++) {
		id_of(at, i);
		if (strlen(at) == len && memcmp(at, id, len) == 0) {
			return i;
		}
	}
	return -1;
}

/* "<a>/<b>[/<c>]" into @p n numbers (2 or 3); false for anything else. */
static bool parse_nums(const char *key, uint8_t *out, uint8_t n)
{
	const char *p = key;

	for (uint8_t k = 0; k < n; k++) {
		char *end = NULL;
		const unsigned long v = strtoul(p, &end, 10);
		const char want = (k + 1U < n) ? '/' : '\0';

		if (end == p || *end != want || v > UINT8_MAX) {
			return false;
		}
		out[k] = (uint8_t)v;
		p = end + 1;
	}
	return true;
}

static bool was_loaded(uint8_t i, uint8_t ch, uint8_t proc)
{
	for (uint8_t k = 0U; k < loaded_count; k++) {
		if (loaded[k].part == i && loaded[k].ch == ch && loaded[k].proc == proc) {
			return true;
		}
	}
	return false;
}

/* Hand a stored result to part @p i's adapter. @return true when it took it. */
static bool import(uint8_t i, uint8_t ch, uint8_t proc, const uint8_t *buf, size_t len)
{
	const struct remappr_part *part = remappr_part_at(i);

	if (part == NULL || part->api->result_import == NULL) {
		return false;
	}
	if (part->api->result_import(part->dev, ch, proc, buf, len) != 0) {
		LOG_WRN("%s: stored result of procedure %u refused", part->desc->name, proc);
		return false;
	}
	if (loaded_count < LOADED_MAX) {
		loaded[loaded_count++] = (struct loaded_result){i, ch, proc};
	}
	return true;
}

/* A result under an index key: the part at that index if it has the
 * procedure, else the one part that has it; -1 when there is none or several. */
static int owner_of(uint8_t i, uint8_t proc)
{
	const struct remappr_part *at = remappr_part_at(i);
	int found = -1;

	if (at != NULL && remappr_part_procedure_find(at->desc, proc) != NULL) {
		return i;
	}
	for (uint8_t k = 0U; k < remappr_part_count(); k++) {
		if (remappr_part_procedure_find(remappr_part_at(k)->desc, proc) == NULL) {
			continue;
		}
		if (found >= 0) {
			return -1;
		}
		found = k;
	}
	return found;
}

/* Drop the older key @p old; counted as left when that fails. */
static void drop_old(const char *old)
{
	if (settings_delete(old) != 0) {
		old_kept = true;
	}
}

/* Move a result stored under @p old (index @p i) to its owner's id key. One
 * that stays (another image's, refused, not stored) sets old_kept. */
static void migrate(const char *old, uint8_t i, uint8_t ch, uint8_t proc, const uint8_t *buf,
		    size_t len)
{
	const int owner = owner_of(i, proc);
	char now[KEY_LEN];

	if (owner >= 0 && was_loaded((uint8_t)owner, ch, proc)) {
		/* Restored from a newer key already. Dropped only when the index
		 * names that part: another image on this flash may have its own
		 * part with this procedure at that index. */
		if (owner == i) {
			drop_old(old);
		} else {
			old_kept = true;
		}
		return;
	}
	if (owner < 0 || !import((uint8_t)owner, ch, proc, buf, len)) {
		old_kept = true; /* not this image's, or refused */
		return;
	}
	key_of(now, (uint8_t)owner, ch, proc);
	if (settings_save_one(now, buf, len) != 0) {
		old_kept = true;
		return;
	}
	drop_old(old);
	LOG_INF("%s: result of procedure %u moved to %s", remappr_part_at(owner)->desc->name, proc,
		now);
}

/* Read the value a callback offers into @p buf; false when it does not fit. */
static bool read_value(size_t len, settings_read_cb read_cb, void *cb_arg, uint8_t *buf)
{
	return len <= CONFIG_REMAPPR_PART_RESULT_MAX && read_cb(cb_arg, buf, len) == (ssize_t)len;
}

/* An older key's value, read; one that cannot be read counts as left, so the
 * marker is not written over a result no start has moved. */
static bool read_old_value(size_t len, settings_read_cb read_cb, void *cb_arg, uint8_t *buf)
{
	if (read_value(len, read_cb, cb_arg, buf)) {
		return true;
	}
	old_kept = true;
	return false;
}

/* Pass 1: remappr/part/<part id>/<channel>/<procedure>. */
static int load_id_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		      void *param)
{
	uint8_t buf[CONFIG_REMAPPR_PART_RESULT_MAX];
	const char *slash = strchr(key, '/');
	uint8_t at[2];

	ARG_UNUSED(param);
	if (strcmp(key, MOVED_NAME) == 0) {
		moved_marked = true;
		return 0;
	}
	if (slash == NULL || memchr(key, '-', (size_t)(slash - key)) == NULL ||
	    !parse_nums(slash + 1, at, 2U) || !read_value(len, read_cb, cb_arg, buf)) {
		return 0;
	}

	const int i = index_of(key, (size_t)(slash - key));

	if (i >= 0) {
		(void)import((uint8_t)i, at[0], at[1], buf, len);
	}
	return 0;
}

/* Pass 2: remappr/part/<index>/<channel>/<procedure>, moved to the id key. */
static int load_index_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
			 void *param)
{
	uint8_t buf[CONFIG_REMAPPR_PART_RESULT_MAX];
	char old[IDX_KEY_LEN];
	uint8_t at[3];

	ARG_UNUSED(param);
	if (!parse_nums(key, at, 3U) || !read_old_value(len, read_cb, cb_arg, buf)) {
		return 0;
	}
	snprintf(old, IDX_KEY_LEN, SUBTREE "/%u/%u/%u", at[0], at[1], at[2]);
	migrate(old, at[0], at[1], at[2], buf, len);
	return 0;
}

/* Pass 3: remappr/sensor/<index>/<procedure>, channel 0's. */
static int load_old_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		       void *param)
{
	uint8_t buf[CONFIG_REMAPPR_PART_RESULT_MAX];
	char old[OLD_KEY_LEN];
	uint8_t at[2];

	ARG_UNUSED(param);
	if (!parse_nums(key, at, 2U) || !read_old_value(len, read_cb, cb_arg, buf)) {
		return 0;
	}
	snprintf(old, OLD_KEY_LEN, OLD_SUBTREE "/%u/%u", at[0], at[1]);
	migrate(old, at[0], 0U, at[1], buf, len);
	return 0;
}

/* Passes 2 and 3, then the marker once nothing older is left. */
static int move_old_keys(void)
{
	static const uint8_t one = 1U;
	int err = settings_load_subtree_direct(SUBTREE, load_index_cb, NULL);

	if (err == 0) {
		err = settings_load_subtree_direct(OLD_SUBTREE, load_old_cb, NULL);
	}
	if (err != 0 || old_kept) {
		return err;
	}
	err = settings_save_one(MOVED_KEY, &one, sizeof(one));
	if (err != 0) {
		LOG_WRN("Part results: moved marker not stored (%d)", err);
	}
	return 0;
}

void part_store_load(void)
{
	int err = settings_subsys_init();

	loaded_count = 0U;
	moved_marked = false;
	old_kept = false;
	if (err == 0) {
		err = settings_load_subtree_direct(SUBTREE, load_id_cb, NULL);
	}
	if (err == 0 && !moved_marked) {
		err = move_old_keys();
	}
	if (err != 0) {
		LOG_WRN("Part results not loaded (%d)", err);
	}
}

void part_store_save(uint8_t i, uint8_t ch, uint8_t proc)
{
	const struct remappr_part *part = remappr_part_at(i);
	uint8_t buf[CONFIG_REMAPPR_PART_RESULT_MAX];
	char key[KEY_LEN];

	if (part->api->result_export == NULL) {
		return;
	}

	const int n = part->api->result_export(part->dev, ch, proc, buf, sizeof(buf));

	if (n == -ENOENT) {
		part_store_forget(i, ch, proc); /* an UNDO back to no result */
		return;
	}
	if (n < 0) {
		LOG_WRN("%s: result of procedure %u not exported (%d)", part->desc->name,
			proc, n);
		return;
	}
	key_of(key, i, ch, proc);

	const int err = settings_save_one(key, buf, (size_t)n);

	if (err != 0) {
		LOG_WRN("%s: result of procedure %u not stored (%d)", part->desc->name, proc,
			err);
	}
}

void part_store_forget(uint8_t i, uint8_t ch, uint8_t proc)
{
	char key[KEY_LEN];

	key_of(key, i, ch, proc);

	const int err = settings_delete(key);

	if (err != 0) {
		LOG_WRN("%s: result of procedure %u not forgotten (%d)",
			remappr_part_at(i)->desc->name, proc, err);
	}
}

#else /* !CONFIG_SETTINGS */

void part_store_load(void)
{
}

void part_store_save(uint8_t i, uint8_t ch, uint8_t proc)
{
	ARG_UNUSED(i);
	ARG_UNUSED(ch);
	ARG_UNUSED(proc);
}

void part_store_forget(uint8_t i, uint8_t ch, uint8_t proc)
{
	ARG_UNUSED(i);
	ARG_UNUSED(ch);
	ARG_UNUSED(proc);
}

#endif /* CONFIG_SETTINGS */
