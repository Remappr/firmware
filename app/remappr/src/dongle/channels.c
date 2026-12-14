/*
 * Remappr dongle — the hop map at rest and the slot-by-slot roll-out of a
 * user-requested channel change (DONGLE CHANGE_CHANNELS, §16).
 *
 * Every node remembers the map it last heard, so a dongle reboot keeps the map
 * (stored after each change). A planned change moves one slot every few hop
 * cycles: a node that misses that beacon still shares the other channels, hears
 * the next beacon and follows.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "dongle_internal.h"

LOG_MODULE_DECLARE(remappr_dongle_hub, CONFIG_REMAPPR_DONGLE_LOG_LEVEL);

#define CHMAP_SUBTREE "remappr/dgl"
#define CHMAP_KEY     CHMAP_SUBTREE "/chmap"

/* Hop cycles between two slot changes of a roll-out. */
#define STEP_HOP_CYCLES ((uint32_t)CONFIG_REMAPPR_DONGLE_CHMAP_STEP_HOP_CYCLES)

static int chmap_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			 void *cb_arg, void *param)
{
	uint8_t blob[REMAPPR_HUB_CHANMAP_BLOB_MAX];

	ARG_UNUSED(param);
	if (key == NULL || strcmp(key, "chmap") != 0 || len > sizeof(blob) ||
	    read_cb(cb_arg, blob, len) != (ssize_t)len) {
		return 0;
	}
	if (remappr_hub_chanmap_load(&hub, blob, len) != REMAPPR_RP_OK) {
		LOG_WRN("Stored hop map does not match this dongle's channels; using the seed");
		return 0;
	}
	LOG_INF("Hop map restored (gen %u)", hub.chanmap.map_gen);
	return 0;
}

void dongle_channels_load(void)
{
	(void)settings_load_subtree_direct(CHMAP_SUBTREE, chmap_load_cb, NULL);
}

/* The roll-out runs inside the beacon window, so it must not write flash
 * there: an NVS write (or the page erase its GC may need) stalls the CPU
 * while the dongle is timing beacons for every node. The window only encodes
 * the map; a work item on the system workqueue stores the newest one once
 * the map has stopped changing for CONFIG_REMAPPR_DONGLE_CHMAP_SAVE_DELAY_MS
 * (one write per roll-out instead of one per slot). */
static struct k_spinlock pend_lock;
static uint8_t pend_blob[REMAPPR_HUB_CHANMAP_BLOB_MAX];
static int pend_len;

static void save_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	uint8_t blob[REMAPPR_HUB_CHANMAP_BLOB_MAX];
	k_spinlock_key_t key = k_spin_lock(&pend_lock);
	int n = pend_len;

	memcpy(blob, pend_blob, sizeof(blob));
	k_spin_unlock(&pend_lock, key);
	if (n <= 0) {
		return;
	}

	int err = settings_save_one(CHMAP_KEY, blob, (size_t)n);

	if (err) {
		LOG_WRN("Hop map store failed (%d)", err);
	}
}

static K_WORK_DELAYABLE_DEFINE(save_work, save_work_fn);

static void save(void)
{
	uint8_t blob[REMAPPR_HUB_CHANMAP_BLOB_MAX];
	int n = remappr_hub_chanmap_save(&hub, blob, sizeof(blob));

	if (n < 0) {
		LOG_WRN("Hop map encode failed (%d)", n);
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&pend_lock);

	memcpy(pend_blob, blob, (size_t)n);
	pend_len = n;
	k_spin_unlock(&pend_lock, key);
	(void)k_work_reschedule(&save_work, K_MSEC(CONFIG_REMAPPR_DONGLE_CHMAP_SAVE_DELAY_MS));
}

void dongle_channels_tick(uint32_t period_num)
{
	static uint32_t last_step;
	const uint32_t spacing = STEP_HOP_CYCLES * hub.chanmap.count * REMAPPR_RADIO_HOP_PERIODS;

	if (!hub.chanmap.plan_active || (period_num - last_step) < spacing) {
		return;
	}
	last_step = period_num;
	if (remappr_chanmap_plan_step(&hub.chanmap)) {
		save();
		LOG_INF("Channel change: one slot moved (gen %u)", hub.chanmap.map_gen);
		return;
	}
	LOG_INF("Channel change done");
}
