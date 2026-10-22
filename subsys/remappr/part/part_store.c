// Pattern check: no GoF pattern (-) — rejected — settings load/save of opaque per-unit blobs, keyed by sensor and procedure.
/*
 * Remappr sensor subsystem — procedure results kept per unit (sensor-settings
 * plan §2): a finished lift calibration belongs to this sensor on this
 * surface, never to a config, so it lives in the settings store under
 * remappr/part/<index>/<channel>/<procedure id> as the adapter exported it,
 * and goes back to the adapter at start (a result under the older
 * remappr/sensor/<index>/<procedure id> moves to channel 0 once). Without CONFIG_SETTINGS a result lasts until
 * the unit restarts.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "part_internal.h"

LOG_MODULE_DECLARE(remappr_part);

#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

#define SUBTREE     "remappr/part"
#define OLD_SUBTREE "remappr/sensor" /* before channels: <index>/<procedure> */
#define KEY_LEN     sizeof(SUBTREE "/255/255/255")
#define OLD_KEY_LEN sizeof(OLD_SUBTREE "/255/255")

static void key_of(char *key, uint8_t i, uint8_t ch, uint8_t proc)
{
	snprintf(key, KEY_LEN, SUBTREE "/%u/%u/%u", i, ch, proc);
}

/* "<a>/<b>[/<c>]" into @p n numbers (2 or 3); false for anything else. */
static bool parse_key(const char *key, uint8_t *out, uint8_t n)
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

/* Hand a stored result to part @p i's adapter. */
static void import(uint8_t i, uint8_t ch, uint8_t proc, const uint8_t *buf, size_t len)
{
	const struct remappr_part *part = remappr_part_at(i);

	if (part == NULL || part->api->result_import == NULL) {
		return;
	}
	if (part->api->result_import(part->dev, ch, proc, buf, len) != 0) {
		LOG_WRN("%s: stored result of procedure %u refused", part->desc->name, proc);
	}
}

static int load_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		   void *param)
{
	uint8_t buf[CONFIG_REMAPPR_PART_RESULT_MAX];
	uint8_t at[3];

	ARG_UNUSED(param);
	if (!parse_key(key, at, 3U) || len > sizeof(buf) ||
	    read_cb(cb_arg, buf, len) != (ssize_t)len) {
		return 0;
	}
	import(at[0], at[1], at[2], buf, len);
	return 0;
}

/* A result stored before channels (remappr/sensor/<index>/<procedure>): it is
 * channel 0's. Imported, then moved to the new key. */
static int load_old_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		       void *param)
{
	uint8_t buf[CONFIG_REMAPPR_PART_RESULT_MAX];
	char old[OLD_KEY_LEN];
	char now[KEY_LEN];
	uint8_t at[2];

	ARG_UNUSED(param);
	if (!parse_key(key, at, 2U) || len > sizeof(buf) ||
	    read_cb(cb_arg, buf, len) != (ssize_t)len) {
		return 0;
	}
	import(at[0], 0U, at[1], buf, len);
	key_of(now, at[0], 0U, at[1]);
	snprintf(old, OLD_KEY_LEN, OLD_SUBTREE "/%u/%u", at[0], at[1]);
	if (settings_save_one(now, buf, len) == 0) {
		(void)settings_delete(old);
	}
	return 0;
}

void part_store_load(void)
{
	int err = settings_subsys_init();

	if (err == 0) {
		err = settings_load_subtree_direct(OLD_SUBTREE, load_old_cb, NULL);
	}
	if (err == 0) {
		err = settings_load_subtree_direct(SUBTREE, load_cb, NULL);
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
		LOG_WRN("Part %u: result of procedure %u not forgotten (%d)", i, proc, err);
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
