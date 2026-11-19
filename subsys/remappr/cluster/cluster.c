// pattern-check: skip — settings-backed state + strap read, no abstraction.
/*
 * Cluster identity service (include/remappr/cluster.h).
 *
 * The id is stored under "remappr/cluster/id" as u64 id (LE) + u8 source. The
 * side comes from the strap (side-gpios on a node-bus port: active = right);
 * the stored side arrives with SET_SIDE (D3 part 3).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>

#include <remappr/cluster.h>
#include <remappr/function.h>
#include <remappr/node_proto.h>
#include <remappr/node_uid.h>

#if __has_include(<app_version.h>)
#include <app_version.h>
#else
#define APP_VERSION_MAJOR 0
#define APP_VERSION_MINOR 0
#define APP_PATCHLEVEL    0
#endif

LOG_MODULE_REGISTER(remappr_cluster, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

#define DT_DRV_COMPAT remappr_node_bus_port

#define ID_KEY  "remappr/cluster/id"
#define ID_WIRE 9U

static struct remappr_cluster_ident ident = {
	.side = REMAPPR_SIDE_NONE,
};
static struct k_spinlock lock;

static bool build_locked(const struct remappr_cluster_id *id)
{
	return IS_ENABLED(CONFIG_REMAPPR_CLUSTER_ID_LOCK) &&
	       id->source == REMAPPR_CLUSTER_ID_BUILD &&
	       id->id == (uint64_t)CONFIG_REMAPPR_CLUSTER_ID;
}

/* Set the id and persist it; a failed write keeps the id for this boot. */
static void id_store(const struct remappr_cluster_id *id)
{
	uint8_t buf[ID_WIRE];

	K_SPINLOCK(&lock) {
		ident.id = *id;
		ident.locked = build_locked(id);
	}
	if (!IS_ENABLED(CONFIG_SETTINGS)) {
		return;
	}
	sys_put_le64(id->id, buf);
	buf[8] = id->source;

	int err = settings_save_one(ID_KEY, buf, sizeof(buf));

	if (err != 0) {
		LOG_WRN("cluster id not stored (%d)", err);
	}
}

#if IS_ENABLED(CONFIG_SETTINGS)
static int id_load_cb(const char *key, size_t len, settings_read_cb read_cb,
		      void *cb_arg, void *param)
{
	struct remappr_cluster_id *out = param;
	uint8_t buf[ID_WIRE];

	if (key != NULL || len != sizeof(buf) ||
	    read_cb(cb_arg, buf, sizeof(buf)) != (ssize_t)sizeof(buf)) {
		return 0; /* not our exact key, or a foreign size: ignore */
	}
	out->id = sys_get_le64(buf);
	out->source = buf[8];
	return 0;
}
#endif

static struct remappr_cluster_id id_load(void)
{
	struct remappr_cluster_id stored = {0};

#if IS_ENABLED(CONFIG_SETTINGS)
	int err = settings_subsys_init();

	if (err == 0) {
		err = settings_load_subtree_direct(ID_KEY, id_load_cb, &stored);
	}
	if (err != 0) {
		LOG_WRN("cluster id not loaded (%d)", err);
	}
#endif
	return stored;
}

#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(side_gpios)
#define SIDE_STRAP(n) IF_ENABLED(DT_INST_NODE_HAS_PROP(n, side_gpios), \
				 (GPIO_DT_SPEC_INST_GET(n, side_gpios),))
static const struct gpio_dt_spec side_straps[] = {
	DT_INST_FOREACH_STATUS_OKAY(SIDE_STRAP)
};

/* The first strap decides: active = right, inactive = left. */
static void side_from_strap(void)
{
	const struct gpio_dt_spec *s = &side_straps[0];
	int v = -ENODEV;

	if (gpio_is_ready_dt(s) && gpio_pin_configure_dt(s, GPIO_INPUT) == 0) {
		v = gpio_pin_get_dt(s);
	}
	if (v < 0) {
		LOG_WRN("side strap unreadable (%d)", v);
		return;
	}
	ident.side = (v != 0) ? REMAPPR_SIDE_RIGHT : REMAPPR_SIDE_LEFT;
	ident.side_source = REMAPPR_SIDE_SRC_STRAP;
}
#else
static void side_from_strap(void)
{
}
#endif

int remappr_cluster_init(void)
{
	const struct remappr_cluster_id stored = id_load();
	const struct remappr_cluster_id id =
		remappr_cluster_id_boot(&stored, (uint64_t)CONFIG_REMAPPR_CLUSTER_ID);

	if (id.id != stored.id || id.source != stored.source) {
		id_store(&id);
	} else {
		K_SPINLOCK(&lock) {
			ident.id = id;
			ident.locked = build_locked(&id);
		}
	}
	side_from_strap();
	LOG_INF("cluster id %016llx (source %u), side %u (source %u)",
		(unsigned long long)ident.id.id, ident.id.source, ident.side,
		ident.side_source);
	return 0;
}

void remappr_cluster_ident_get(struct remappr_cluster_ident *out)
{
	K_SPINLOCK(&lock) {
		*out = ident;
	}
}

uint64_t remappr_cluster_id_get(void)
{
	uint64_t id;

	K_SPINLOCK(&lock) {
		id = ident.id.id;
	}
	return id;
}

bool remappr_cluster_on_peer_id(const struct remappr_cluster_id *peer,
				bool peer_is_coordinator)
{
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
	if (!remappr_cluster_id_should_adopt(&me.id, peer, peer_is_coordinator,
					     me.locked)) {
		return false;
	}
	LOG_INF("adopting cluster id %016llx (source %u)",
		(unsigned long long)peer->id, peer->source);
	id_store(peer);
	return true;
}

bool remappr_cluster_mint_if_none(void)
{
	uint8_t seed[REMAPPR_NODE_UID_LEN + 12U];
	struct remappr_cluster_id id = {.source = REMAPPR_CLUSTER_ID_MINTED};

	if (remappr_cluster_id_get() != 0U) {
		return false;
	}
	/* shortcut: UID + uptime + cycle counter instead of an RNG, so images
	 * without an entropy driver mint too; unique per chip and per mint. Use
	 * sys_csrand_get() if ids must be unguessable. */
	(void)remappr_node_uid(seed);
	sys_put_le64((uint64_t)k_uptime_ticks(), &seed[REMAPPR_NODE_UID_LEN]);
	sys_put_le32(k_cycle_get_32(), &seed[REMAPPR_NODE_UID_LEN + 8U]);
	id.id = remappr_uid_hash(seed, sizeof(seed));
	id.id = (id.id != 0U) ? id.id : 1U;
	LOG_INF("minted cluster id %016llx", (unsigned long long)id.id);
	id_store(&id);
	return true;
}

void remappr_cluster_hello_fill(struct remappr_hello *hello)
{
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
	hello->uid_len = REMAPPR_NODE_UID_LEN;
	(void)remappr_node_uid(hello->uid);
	hello->caps |= REMAPPR_NODE_CAP_CLUSTER_ID | REMAPPR_NODE_CAP_SIDE;
	hello->has_cluster = true;
	hello->cluster_id = me.id.id;
	hello->id_source = me.id.source;
	hello->function_bits = REMAPPR_FUNCTION_BITS;
	hello->fw_major = APP_VERSION_MAJOR;
	hello->fw_minor = APP_VERSION_MINOR;
	hello->fw_patch = APP_PATCHLEVEL;
	hello->has_side = true;
	hello->side = me.side;
	hello->side_source = me.side_source;
}
