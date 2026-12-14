// Pattern check: Strategy (Tier 1) — extended — fills remappr_control_host_ops (as part_control.c fills the PART ops) and registers a screen value source; the store is lib/host_values.
/*
 * Remappr host values service (display part design §4): serves the HOST
 * namespace into the store (lib/host_values) and gives the screens each value
 * as source REMAPPR_SCREEN_SRC_HOST + key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <remappr/control.h>
#include <remappr/control_contributor.h>
#include <remappr/host_values.h>
#include <remappr/host_values_svc.h>
#include <remappr/screen_svc.h>

static struct remappr_host_store store;
static K_MUTEX_DEFINE(store_lock);
static bool store_up;

static uint32_t now_ms(void)
{
	return k_uptime_get_32();
}

/* The store, set up on first use (store_lock held). */
static struct remappr_host_store *held(void)
{
	if (!store_up) {
		remappr_host_store_init(&store, CONFIG_REMAPPR_HOST_VALUES_TTL_MS);
		store_up = true;
	}
	return &store;
}

static int op_keys(void *user, uint8_t *out, uint8_t cap)
{
	ARG_UNUSED(user);
	return remappr_screen_host_keys(out, cap);
}

static int op_set(void *user, uint8_t key, uint8_t type, uint8_t off, uint8_t total,
		  const uint8_t *data, size_t len)
{
	ARG_UNUSED(user);
	k_mutex_lock(&store_lock, K_FOREVER);
	const int rc = remappr_host_store_set(held(), key, type, off, total, data, len, now_ms());

	k_mutex_unlock(&store_lock);
	if (rc > 0) {
		remappr_screen_changed();
	}
	return rc;
}

static void op_clear(void *user)
{
	ARG_UNUSED(user);
	k_mutex_lock(&store_lock, K_FOREVER);
	remappr_host_store_clear(held());
	k_mutex_unlock(&store_lock);
	remappr_screen_changed();
}

static const struct remappr_control_host_ops host_ops = {
	.keys = op_keys,
	.set = op_set,
	.clear = op_clear,
};

void remappr_host_values_control_wire(struct remappr_control *c)
{
	remappr_control_set_host_ops(c, &host_ops, NULL);
}

/* What the host shows on screens: the HOST namespace, on any image. */
REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(remappr_host_values, remappr_host_values_control_wire);

static int screen_read(uint8_t id, struct remappr_screen_value *v)
{
	struct remappr_host_value hv;

	k_mutex_lock(&store_lock, K_FOREVER);
	int rc = remappr_host_store_get(held(), (uint8_t)(id - REMAPPR_SCREEN_SRC_HOST), now_ms(),
					&hv);

	if (rc == 0 && hv.type == REMAPPR_HOST_TEXT) {
		v->text_len = (uint8_t)MIN((size_t)hv.len, sizeof(v->text));
		memcpy(v->text, hv.text, v->text_len);
	}
	k_mutex_unlock(&store_lock);
	if (rc == 0 && hv.type != REMAPPR_HOST_TEXT) {
		v->num = hv.num;
	}
	if (rc == 0 && hv.type == REMAPPR_HOST_TEXT && hv.len == 0U) {
		rc = -ENODATA; /* an empty text shows "--" */
	}
	return rc;
}

REMAPPR_SCREEN_SOURCE_DEFINE(host_values_screen, REMAPPR_SCREEN_SRC_HOST + 1,
			     REMAPPR_SCREEN_SRC_HOST + REMAPPR_HOST_KEY_MAX, screen_read);
