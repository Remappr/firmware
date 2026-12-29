// pattern-check: skip — settings-backed state + strap read, no abstraction.
/*
 * Cluster identity service (subsys/remappr/cluster/include/remappr/cluster.h).
 *
 * The id is stored under "remappr/cluster/id" as u64 id (LE) + u8 source, the
 * side SET_SIDE stored under "remappr/cluster/side" as u8. The strap (side-gpios
 * on a node-bus port: active = right) outranks a stored side, which outranks an
 * inferred one (§5.2, D7): the USB rule or a peer's complement, remembered under
 * "remappr/cluster/side_inf" as u8 side + u8 flags. Each peer's claimed side
 * comes in its HEARTBEAT side tail; a half that loses a conflict runs the
 * complement. The coordinator keeps each member's HELLO identity for the
 * CLUSTER namespace's GET_MEMBERS.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>

#include <remappr/cluster.h>
#include <remappr/cluster_ns.h>
#include <remappr/control_contributor.h>
#include <remappr/node_bus.h>
#include <remappr/node_election.h>
#include <remappr/node_roster.h>
#include <remappr/function.h>
#include <remappr/node_proto.h>
#include <remappr/node_uid.h>
#include <remappr/side_parts.h>
#if IS_ENABLED(CONFIG_REMAPPR_USBD)
#include <remappr/usbd.h>
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
#include <remappr/peer_esb.h>
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_PEER)
#include <remappr/peer.h>
#endif

#include "cluster_relay.h"
#include "cluster_gamepad.h"
#if IS_ENABLED(CONFIG_REMAPPR_IDENTITY)
#include <remappr/identity.h>
#include <remappr/role.h>
#endif
#if IS_ENABLED(CONFIG_REMAPPR_APP_LOOP)
#include <remappr/app_loop.h>
#endif

#if __has_include(<app_version.h>)
#include <app_version.h>
#else
#define APP_VERSION_MAJOR 0
#define APP_VERSION_MINOR 0
#define APP_PATCHLEVEL    0
#endif

LOG_MODULE_REGISTER(remappr_cluster, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);


#define ID_KEY   "remappr/cluster/id"
#define ID_WIRE  9U
#define SIDE_KEY "remappr/cluster/side"
#define SYNCED_KEY "remappr/cluster/synced"
#define SIDE_INF_KEY "remappr/cluster/side_inf"

static struct remappr_cluster_ident ident = {
	.side = REMAPPR_SIDE_NONE,
};
static struct k_spinlock lock;

/* §5.2 side resolution (lock-guarded): this half's claim, each port's peer
 * claim (zero = none heard) and the side map's side count. */
#define SIDE_PEERS MAX(1, DT_NUM_INST_STATUS_OKAY(remappr_node_bus_port) + \
			  DT_NUM_INST_STATUS_OKAY(remappr_cluster_port))
static struct remappr_side_claim claim = {.side = REMAPPR_SIDE_NONE};
static struct remappr_side_claim peers[SIDE_PEERS];
static uint8_t side_count;

/* The USB rule's side: a port's usb-side (board-gen), else left; enum index 0/1 =
 * REMAPPR_SIDE_LEFT/RIGHT. */
#define USB_SIDE_OF(node_id) DT_ENUM_IDX_OR(node_id, usb_side, REMAPPR_SIDE_LEFT),
static const uint8_t usb_side[] = {
	DT_FOREACH_STATUS_OKAY(remappr_node_bus_port, USB_SIDE_OF)
	DT_FOREACH_STATUS_OKAY(remappr_cluster_port, USB_SIDE_OF)
	REMAPPR_SIDE_LEFT,
};

/* What the coordinator heard from each member (lock-guarded). */
static struct remappr_cluster_member members[REMAPPR_ROSTER_MAX];
static uint8_t member_count;
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_LATENCY)
/* §11.1: each member's capture → arrival histogram, at its members[] index. */
static struct remappr_lat_hist latency[REMAPPR_ROSTER_MAX];
#endif

/* Pending NS_CLUSTER events (lock-guarded). Lossy: a full ring drops the
 * oldest, and the app re-reads GET_MEMBERS on any event. */
#define EVENT_RING 4U
static struct remappr_cluster_event events[EVENT_RING];
static uint8_t event_head;
static uint8_t event_count;
static uint16_t coordinator_id = 0xFFFFU;

static void event_push(uint8_t id, uint16_t short_id, const uint8_t *uid, uint8_t uid_len)
{
	struct remappr_cluster_event ev = {.id = id, .short_id = short_id};

	ev.uid_len = MIN(uid_len, (uint8_t)sizeof(ev.uid));
	if (uid != NULL) {
		memcpy(ev.uid, uid, ev.uid_len);
	}
	K_SPINLOCK(&lock) {
		events[(event_head + event_count) % EVENT_RING] = ev;
		if (event_count < EVENT_RING) {
			event_count++;
		} else {
			event_head = (event_head + 1U) % EVENT_RING;
		}
	}
#if IS_ENABLED(CONFIG_REMAPPR_APP_LOOP)
	remappr_app_loop_wake();
#endif
}

void remappr_cluster_on_config_refused(uint32_t version, uint32_t crc, uint8_t reason)
{
	uint8_t data[REMAPPR_CLUSTER_EVENT_DATA_MAX];

	sys_put_le32(version, data);
	sys_put_le32(crc, &data[4]);
	data[8] = reason;
	LOG_WRN("kept own config, refused v%u crc 0x%08x (reason %u)", version, crc, reason);
	event_push(REMAPPR_CLUSTER_EVENT_CONFIG_REFUSED, remappr_node_bus_my_short_id(), data,
		   sizeof(data));
}

/* The coordinator's firmware major (§5.9), 0xFFFF = unknown. */
static uint16_t parent_major = 0xFFFFU;

void remappr_cluster_on_parent(bool has_tail, uint8_t fw_major)
{
	parent_major = has_tail ? fw_major : 0xFFFFU;
}

bool remappr_cluster_coordinator_major_ok(void)
{
	const uint16_t m = parent_major;

	return m > UINT8_MAX || m == APP_VERSION_MAJOR;
}

bool remappr_cluster_event_take(struct remappr_cluster_event *out)
{
	bool got = false;

	K_SPINLOCK(&lock) {
		if (event_count != 0U) {
			*out = events[event_head];
			event_head = (event_head + 1U) % EVENT_RING;
			event_count--;
			got = true;
		}
	}
	return got;
}

size_t remappr_cluster_event_payload(const struct remappr_cluster_event *ev, uint8_t *out,
				     size_t cap)
{
	const size_t len = 3U + ev->uid_len;

	if (cap < len) {
		return 0;
	}
	sys_put_le16(ev->short_id, out);
	out[2] = ev->uid_len;
	memcpy(&out[3], ev->uid, ev->uid_len);
	return len;
}

void remappr_cluster_on_coordinator(uint16_t id)
{
	uint8_t uid[REMAPPR_NODE_UID_LEN];
	bool changed = false;

	K_SPINLOCK(&lock) {
		changed = coordinator_id != id;
		coordinator_id = id;
	}
	if (!changed) {
		return;
	}
	/* This node's own UID when it is the coordinator; a remote one's is not
	 * kept on a follower. */
	const bool self = remappr_node_bus_is_main();

	if (self) {
		(void)remappr_node_uid(uid);
	}
	event_push(REMAPPR_CLUSTER_EVENT_COORDINATOR_CHANGED, id, uid,
		   self ? REMAPPR_NODE_UID_LEN : 0U);
}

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

static int side_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	uint8_t *out = param;

	if (key != NULL || len != 1U || read_cb(cb_arg, out, 1U) != 1) {
		return 0;
	}
	return 0;
}

static int side_inf_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			    void *cb_arg, void *param)
{
	uint8_t buf[2];

	if (key == NULL && len == sizeof(buf) &&
	    read_cb(cb_arg, buf, sizeof(buf)) == (ssize_t)sizeof(buf)) {
		memcpy(param, buf, sizeof(buf));
	}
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

/* The stored side (SET_SIDE), REMAPPR_SIDE_NONE when there is none. */
static uint8_t side_load(void)
{
	uint8_t side = REMAPPR_SIDE_NONE;

#if IS_ENABLED(CONFIG_SETTINGS)
	(void)settings_load_subtree_direct(SIDE_KEY, side_load_cb, &side);
#endif
	return side;
}

/* The remembered inferred side (§5.2): side + flags, side NONE when none. */
static void side_inf_load(uint8_t out[2])
{
	out[0] = REMAPPR_SIDE_NONE;
	out[1] = 0U;
#if IS_ENABLED(CONFIG_SETTINGS)
	(void)settings_load_subtree_direct(SIDE_INF_KEY, side_inf_load_cb, out);
#endif
}

/* Remember an inferred side; REMAPPR_SIDE_NONE forgets it. */
static void side_inf_store(uint8_t side, uint8_t flags)
{
#if IS_ENABLED(CONFIG_SETTINGS)
	const uint8_t v[2] = {side, flags};
	int err = (side == REMAPPR_SIDE_NONE) ? settings_delete(SIDE_INF_KEY)
					      : settings_save_one(SIDE_INF_KEY, v, sizeof(v));

	if (err != 0 && err != -ENOENT) {
		LOG_WRN("inferred side not stored (%d)", err);
	}
#else
	ARG_UNUSED(side);
	ARG_UNUSED(flags);
#endif
}

bool remappr_cluster_config_synced(void)
{
	uint8_t synced = 0U;

#if IS_ENABLED(CONFIG_SETTINGS)
	/* Read at the boot config load, which may run before anyone inits
	 * settings; a missed read would boot a member in the coordinator's role. */
	(void)settings_subsys_init();
	(void)settings_load_subtree_direct(SYNCED_KEY, side_load_cb, &synced);
#endif
	return synced != 0U;
}

void remappr_cluster_set_config_synced(bool synced)
{
#if IS_ENABLED(CONFIG_SETTINGS)
	const uint8_t v = 1U;
	int err = synced ? settings_save_one(SYNCED_KEY, &v, 1U) : settings_delete(SYNCED_KEY);

	if (err != 0 && err != -ENOENT) {
		LOG_WRN("synced flag not stored (%d)", err);
	}
#else
	ARG_UNUSED(synced);
#endif
}

#if DT_ANY_COMPAT_HAS_PROP_STATUS_OKAY(remappr_node_bus_port, side_gpios) || \
	DT_ANY_COMPAT_HAS_PROP_STATUS_OKAY(remappr_cluster_port, side_gpios)
#define SIDE_STRAP(node_id) IF_ENABLED(DT_NODE_HAS_PROP(node_id, side_gpios), \
				       (GPIO_DT_SPEC_GET(node_id, side_gpios),))
static const struct gpio_dt_spec side_straps[] = {
	DT_FOREACH_STATUS_OKAY(remappr_node_bus_port, SIDE_STRAP)
	DT_FOREACH_STATUS_OKAY(remappr_cluster_port, SIDE_STRAP)
};

/* ~25 time constants of a 40 kΩ internal pull into 100 pF of pin and wire. */
#define SIDE_STRAP_SETTLE_US 100U

/* The first strap decides: active = right, inactive = left. */
static void side_from_strap(void)
{
	const struct gpio_dt_spec *s = &side_straps[0];
	int v = -ENODEV;

	if (gpio_is_ready_dt(s) && gpio_pin_configure_dt(s, GPIO_INPUT) == 0) {
		/* An open strap is only its bias pull, which needs time to charge
		 * the pin and trace after the configure; read at once, it is random. */
		k_busy_wait(SIDE_STRAP_SETTLE_US);
		v = gpio_pin_get_dt(s);
	}
	if (v < 0) {
		LOG_WRN("side strap unreadable (%d)", v);
		return;
	}
	claim.side = (v != 0) ? REMAPPR_SIDE_RIGHT : REMAPPR_SIDE_LEFT;
	claim.source = REMAPPR_SIDE_SRC_STRAP;
	claim.flags = 0U;
}
#else
static void side_from_strap(void)
{
}
#endif

/* Start the side-gated parts of the first side known (§5.2, once per boot). */
static void side_parts(uint8_t side)
{
#if IS_ENABLED(CONFIG_REMAPPR_SIDE_PARTS)
	remappr_side_parts_apply(side);
#else
	ARG_UNUSED(side);
#endif
}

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
	const uint8_t stored_side = side_load();
	uint8_t inf[2];

	side_inf_load(inf);
	/* Boot, before the node bus runs: nothing else touches the claim yet. */
	if (stored_side != REMAPPR_SIDE_NONE) {
		claim = (struct remappr_side_claim){stored_side, REMAPPR_SIDE_SRC_STORED, 0U};
	} else if (inf[0] != REMAPPR_SIDE_NONE) {
		claim = (struct remappr_side_claim){inf[0], REMAPPR_SIDE_SRC_INFERRED,
						    inf[1] & REMAPPR_SIDE_FLAG_COMPLEMENT};
	}
	side_from_strap(); /* outranks the stored side */
	K_SPINLOCK(&lock) {
		ident.side = claim.side;
		ident.side_source = claim.source;
		ident.side_flags = claim.flags;
	}
	side_parts(claim.side); /* a strapped, stored or remembered side: at once */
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

static void mint(void)
{
	uint8_t seed[REMAPPR_NODE_UID_LEN + 12U];
	struct remappr_cluster_id id = {.source = REMAPPR_CLUSTER_ID_MINTED};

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
}

bool remappr_cluster_mint_if_none(void)
{
	if (remappr_cluster_id_get() != 0U) {
		return false;
	}
	mint();
	return true;
}

void remappr_cluster_on_member(uint16_t short_id, const struct remappr_hello *hello)
{
	struct remappr_cluster_member m = {
		.short_id = short_id,
		.side = hello->has_side ? hello->side : REMAPPR_SIDE_NONE,
		.function_bits = hello->function_bits,
		.link = REMAPPR_CLUSTER_LINK_NODE_BUS,
		.battery_soc = REMAPPR_CLUSTER_BATTERY_UNKNOWN,
		.fw_major = hello->fw_major,
		.fw_minor = hello->fw_minor,
		.fw_patch = hello->fw_patch,
		.position_base = REMAPPR_CLUSTER_BASE_UNKNOWN,
	};

	bool joined = false;

	memcpy(m.uid, hello->uid, MIN(hello->uid_len, sizeof(m.uid)));
	K_SPINLOCK(&lock) {
		uint8_t i = 0;

		while (i < member_count && members[i].short_id != short_id) {
			i++;
		}
		if (i < ARRAY_SIZE(members)) {
			joined = (i == member_count);
			members[i] = m;
			member_count = MAX(member_count, (uint8_t)(i + 1U));
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_LATENCY)
			if (joined) {
				latency[i] = (struct remappr_lat_hist){0};
			}
#endif
		}
	}
	if (joined) {
		event_push(REMAPPR_CLUSTER_EVENT_MEMBER_JOINED, short_id, m.uid, sizeof(m.uid));
	}
}

void remappr_cluster_on_member_left(uint16_t short_id)
{
	struct remappr_cluster_member gone = {0};
	bool left = false;

	K_SPINLOCK(&lock) {
		for (uint8_t i = 0; i < member_count; i++) {
			if (members[i].short_id == short_id) {
				gone = members[i];
				members[i] = members[--member_count];
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_LATENCY)
				latency[i] = latency[member_count];
#endif
				left = true;
				break;
			}
		}
	}
#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
	remappr_coord_gamepad_left(short_id);
#endif
	if (left) {
		event_push(REMAPPR_CLUSTER_EVENT_MEMBER_LEFT, short_id, gone.uid, sizeof(gone.uid));
	}
}

#if defined(CONFIG_REMAPPR_CLUSTER_PEER)
void remappr_cluster_member_on_peer(uint16_t short_id, uint8_t link)
{
	K_SPINLOCK(&lock) {
		for (uint8_t i = 0; i < member_count; i++) {
			if (members[i].short_id == short_id) {
				members[i].link = link;
				break;
			}
		}
	}
}
#endif

uint8_t remappr_cluster_member_count(void)
{
	return member_count;
}

#if IS_ENABLED(CONFIG_REMAPPR_IDENTITY) && REMAPPR_IDENTITY_NODES_MAX > 0
/* What a member is, from the host functions its HELLO named. */
static uint8_t member_personality(uint32_t fn)
{
	if ((fn & REMAPPR_FN_KEYS_) != 0U) {
		return REMAPPR_PERSONALITY_KEYBOARD_NODE;
	}
	if ((fn & REMAPPR_FN_POINTER) != 0U) {
		return REMAPPR_PERSONALITY_MOUSE_NODE;
	}
	if ((fn & REMAPPR_FN_GAMEPAD) != 0U) {
		return REMAPPR_PERSONALITY_JOYSTICK_NODE;
	}
	return REMAPPR_PERSONALITY_UNKNOWN;
}

/* The identity report's node fields: the coordinator's members, reachable now
 * through CLUSTER.RELAY, so a host lists them without opening this node. A
 * follower lists none: the app reaches members through the coordinator. */
size_t remappr_identity_nodes(struct remappr_identity_node *out, size_t cap)
{
	static const uint8_t no_uid[REMAPPR_IDENTITY_UID_MAX];
	size_t n = 0;

	if (out == NULL || !remappr_node_bus_is_main()) {
		return 0;
	}
	K_SPINLOCK(&lock) {
		for (uint8_t i = 0; i < member_count && n < cap; i++) {
			if (memcmp(members[i].uid, no_uid, sizeof(no_uid)) == 0) {
				continue; /* no UID in its HELLO: a host could not tell it */
			}
			memcpy(out[n].uid, members[i].uid, REMAPPR_IDENTITY_UID_MAX);
			out[n].personality = member_personality(members[i].function_bits);
			out[n].short_id = members[i].short_id; /* its CLUSTER.RELAY address */
			out[n].state = (uint8_t)(BIT(REMAPPR_WIRE_IDN_ONLINE) |
						 BIT(REMAPPR_WIRE_IDN_SECURED) |
						 BIT(REMAPPR_WIRE_IDN_MEMBER));
			n++;
		}
	}
	return n;
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_LATENCY)
void remappr_cluster_latency_record(uint16_t short_id, uint32_t us)
{
	K_SPINLOCK(&lock) {
		for (uint8_t i = 0; i < member_count; i++) {
			if (members[i].short_id == short_id) {
				remappr_lat_add(&latency[i], us);
				break;
			}
		}
	}
}

#if IS_ENABLED(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
static int op_latency(void *user, uint16_t short_id, bool clear, struct remappr_lat_hist *out,
		      uint8_t *link)
{
	int rc = -EINVAL;

	ARG_UNUSED(user);
	K_SPINLOCK(&lock) {
		for (uint8_t i = 0; i < member_count; i++) {
			if (members[i].short_id != short_id) {
				continue;
			}
			*out = latency[i];
			*link = members[i].link;
			if (clear) {
				latency[i] = (struct remappr_lat_hist){0};
			}
			rc = 0;
			break;
		}
	}
	return rc;
}
#endif
#endif

uint8_t remappr_cluster_member_side(uint16_t short_id)
{
	uint8_t side = REMAPPR_SIDE_NONE;

	K_SPINLOCK(&lock) {
		for (uint8_t i = 0; i < member_count; i++) {
			if (members[i].short_id == short_id) {
				side = members[i].side;
				break;
			}
		}
	}
	return side;
}

/* ---- side resolution (§5.2) ---------------------------------------------- */

static bool usb_attached(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_USBD)
	return remappr_usbd_host_attached();
#else
	return false;
#endif
}

/* A half with no side takes a peer's complement, else the USB rule's side.
 * Only a half with a side map infers. Under lock. @return true when inferred. */
static bool side_infer(void)
{
	uint8_t side = REMAPPR_SIDE_NONE;
	uint8_t flags = REMAPPR_SIDE_FLAG_COMPLEMENT;

	if (claim.side != REMAPPR_SIDE_NONE || side_count == 0U) {
		return false;
	}
	for (size_t i = 0; i < ARRAY_SIZE(peers) && side == REMAPPR_SIDE_NONE; i++) {
		side = remappr_side_complement(&peers[i], side_count);
	}
	if (side == REMAPPR_SIDE_NONE && (claim.flags & REMAPPR_SIDE_FLAG_USB) != 0U) {
		side = usb_side[0];
		flags = 0U;
	}
	if (side == REMAPPR_SIDE_NONE) {
		return false;
	}
	claim.side = side;
	claim.source = REMAPPR_SIDE_SRC_INFERRED;
	claim.flags = (claim.flags & REMAPPR_SIDE_FLAG_USB) | flags;
	return true;
}

/* Infer (and remember), then settle the side this half runs against every
 * peer's claim; a changed side re-sends the HELLO so the coordinator re-places
 * this half. */
static void side_resolve(void)
{
	struct remappr_side_claim c;
	uint8_t side;
	bool inferred;
	bool changed;

	K_SPINLOCK(&lock) {
		inferred = side_infer();
		c = claim;
		side = c.side;
		for (size_t i = 0; i < ARRAY_SIZE(peers) && side == c.side; i++) {
			side = remappr_side_effective(&c, &peers[i], side_count);
		}
		changed = ident.side != side || ident.side_source != c.source;
		ident.side = side;
		ident.side_source = c.source;
		ident.side_flags = (c.flags & (uint8_t)~REMAPPR_SIDE_FLAG_CONFLICT) |
				   ((side != c.side) ? REMAPPR_SIDE_FLAG_CONFLICT : 0U);
	}
	if (inferred) {
		/* Outside the lock: a flash write. */
		side_inf_store(c.side, c.flags & REMAPPR_SIDE_FLAG_COMPLEMENT);
		LOG_INF("side %u inferred (%s)", c.side,
			(c.flags & REMAPPR_SIDE_FLAG_COMPLEMENT) ? "complement" : "USB");
	}
	if (changed) {
		LOG_INF("side %u (claimed %u, source %u)", side, c.side, c.source);
		(void)remappr_node_bus_request_rehello();
	}
	side_parts(side);
}

/* This half's USB host link and role, into its claim. */
static void side_sample(void)
{
	const uint8_t usb = usb_attached() ? REMAPPR_SIDE_FLAG_USB : 0U;
	const bool coordinator = remappr_node_bus_is_main();

	K_SPINLOCK(&lock) {
		claim.flags = (claim.flags & (uint8_t)~REMAPPR_SIDE_FLAG_USB) | usb;
		claim.coordinator = coordinator;
	}
}

#if IS_ENABLED(CONFIG_REMAPPR_USBD)
/* A lone half sends no HEARTBEAT, so a USB change resolves too (P4-Q6). */
static void side_usb_work(struct k_work *work)
{
	ARG_UNUSED(work);
	side_sample();
	side_resolve();
}
static K_WORK_DEFINE(side_usb, side_usb_work);

void remappr_cluster_on_usb_change(void)
{
	(void)k_work_submit(&side_usb);
}
#endif

void remappr_cluster_side_tail(uint8_t *out)
{
	side_sample();
	side_resolve();
	K_SPINLOCK(&lock) {
		out[0] = claim.side;
		out[1] = claim.source;
		out[2] = ident.side_flags;
	}
}

void remappr_cluster_on_peer_side(uint8_t port, const uint8_t *tail, bool peer_coordinator)
{
	struct remappr_side_claim c = {0}; /* none heard */
	bool changed = false;

	if (port >= ARRAY_SIZE(peers)) {
		return;
	}
	if (tail != NULL && tail[1] <= REMAPPR_SIDE_SRC_STRAP) {
		c = (struct remappr_side_claim){tail[0], tail[1], tail[2], peer_coordinator};
	}
	K_SPINLOCK(&lock) {
		changed = memcmp(&peers[port], &c, sizeof(c)) != 0;
		peers[port] = c;
	}
	if (changed) {
		side_resolve();
	}
}

void remappr_cluster_set_side_count(uint8_t count)
{
	K_SPINLOCK(&lock) {
		side_count = count;
	}
	side_resolve();
}

/* ---- CLUSTER namespace ops (§7.1) ---------------------------------------- */
void remappr_cluster_on_removed(void)
{
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
#if IS_ENABLED(CONFIG_SETTINGS)
	(void)settings_delete(SIDE_KEY);
#endif
	side_inf_store(REMAPPR_SIDE_NONE, 0U);
	K_SPINLOCK(&lock) {
		if (claim.source != REMAPPR_SIDE_SRC_STRAP) {
			claim.side = REMAPPR_SIDE_NONE;
			claim.source = REMAPPR_SIDE_SRC_NONE;
			claim.flags &= REMAPPR_SIDE_FLAG_USB;
		}
	}
	if (!me.locked) {
		mint(); /* a cluster of its own: the old one must not take it back */
	}
	LOG_INF("removed from the cluster");
	side_resolve();
	(void)remappr_node_bus_request_rehello();
}

#if IS_ENABLED(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)

static remappr_cluster_base_fn base_fn;

void remappr_cluster_set_base_fn(remappr_cluster_base_fn fn)
{
	base_fn = fn;
}

static bool any_link_up(void)
{
	for (uint8_t i = 0; i < remappr_node_bus_port_count(); i++) {
		if (remappr_node_bus_port_ready(i)) {
			return true;
		}
	}
	return false;
}

static bool is_self(uint16_t short_id)
{
	return short_id == REMAPPR_CLUSTER_SELF ||
	       short_id == remappr_node_bus_my_short_id();
}

static void op_info(void *user, struct remappr_cluster_info *out)
{
	struct remappr_cluster_ident me;
	struct remappr_roster r;

	ARG_UNUSED(user);
	remappr_cluster_ident_get(&me);
	(void)remappr_node_bus_roster_get(&r);
	*out = (struct remappr_cluster_info){
		.id = me.id.id,
		.id_source = me.id.source,
		.mode = any_link_up() ? REMAPPR_CLUSTER_MODE_COORDINATED
				      : REMAPPR_CLUSTER_MODE_ALONE,
		.fwd_mode = remappr_node_bus_position_mode_active() ? 1U : 0U,
		.coordinator = (r.count != 0U) ? r.main_id : remappr_node_bus_my_short_id(),
		.member_count = MAX(r.count, (uint8_t)1U),
		.my_short_id = (uint8_t)remappr_node_bus_my_short_id(),
		.my_side = me.side,
		.flags = (me.locked ? REMAPPR_CLUSTER_FLAG_LOCKED : 0U) |
			 (((me.side_flags & REMAPPR_SIDE_FLAG_CONFLICT) != 0U)
				  ? REMAPPR_CLUSTER_FLAG_SIDE_CONFLICT : 0U) |
			 (IS_ENABLED(CONFIG_REMAPPR_CLUSTER_BLE_PEER) ? REMAPPR_CLUSTER_FLAG_BLE_PEER
								      : 0U) |
			 (remappr_node_bus_cluster_psk_present() ? REMAPPR_CLUSTER_FLAG_KEY_HELD
								  : 0U) |
			 (IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_APP) ? REMAPPR_CLUSTER_FLAG_KEY_APP
								     : 0U) |
			 (remappr_node_bus_is_main() ? REMAPPR_CLUSTER_FLAG_COORDINATOR : 0U),
		.my_side_source = me.side_source,
	};
}

static void self_record(struct remappr_cluster_member *m)
{
	struct remappr_hello h = {0};

	remappr_cluster_hello_fill(&h);
	*m = (struct remappr_cluster_member){
		.short_id = remappr_node_bus_my_short_id(),
		.side = h.side,
		.function_bits = h.function_bits,
		.link = REMAPPR_CLUSTER_LINK_SELF,
		.role = remappr_node_bus_is_main() ? (uint8_t)REMAPPR_ROLE_CLUSTER_MAIN
						   : (uint8_t)REMAPPR_ROLE_FOLLOWER,
		.battery_soc = REMAPPR_CLUSTER_BATTERY_UNKNOWN,
		.fw_major = h.fw_major,
		.fw_minor = h.fw_minor,
		.fw_patch = h.fw_patch,
		.position_base = REMAPPR_CLUSTER_BASE_UNKNOWN,
	};
	memcpy(m->uid, h.uid, sizeof(m->uid));
}

/* This node first, then the members it heard (the coordinator's view). */
static uint8_t op_members(void *user, uint8_t start, struct remappr_cluster_member *out,
			  uint8_t cap, uint8_t *total)
{
	struct remappr_cluster_member self;
	uint8_t n = 0;

	ARG_UNUSED(user);
	self_record(&self); /* before the lock: it takes it too */
	K_SPINLOCK(&lock) {
		*total = (uint8_t)(member_count + 1U);
		for (uint8_t i = start; i < *total && n < cap; i++) {
			out[n++] = (i == 0U) ? self : members[i - 1U];
		}
	}
	/* Outside the spinlock: the lookup takes the placer's own lock. */
	for (uint8_t k = 0; k < n && base_fn != NULL; k++) {
		out[k].position_base =
			base_fn(out[k].link == REMAPPR_CLUSTER_LINK_SELF ? NULL : out[k].uid);
	}
	return n;
}

static int op_set_id(void *user, uint64_t id)
{
	struct remappr_cluster_ident me;
	const struct remappr_cluster_id next = {
		.id = id,
		.source = (id != 0U) ? REMAPPR_CLUSTER_ID_APP : REMAPPR_CLUSTER_ID_NONE,
	};

	ARG_UNUSED(user);
	remappr_cluster_ident_get(&me);
	if (me.locked) {
		return -EPERM;
	}
	LOG_INF("app set cluster id %016llx", (unsigned long long)id);
	id_store(&next);
	(void)remappr_node_bus_request_rehello(); /* tell the cluster */
	return 0;
}

static void side_store(uint8_t side)
{
	if (!IS_ENABLED(CONFIG_SETTINGS)) {
		return;
	}
	int err = (side == REMAPPR_SIDE_NONE) ? settings_delete(SIDE_KEY)
					      : settings_save_one(SIDE_KEY, &side, 1U);

	if (err != 0) {
		LOG_WRN("side not stored (%d)", err);
	}
}

static int op_set_side(void *user, uint16_t short_id, uint8_t side)
{
	struct remappr_cluster_ident me;

	ARG_UNUSED(user);
	remappr_cluster_ident_get(&me);
	if (!is_self(short_id) ||
	    (side != REMAPPR_SIDE_NONE && side >= REMAPPR_ROSTER_MAX)) {
		return -EINVAL;
	}
	if (me.side_source == REMAPPR_SIDE_SRC_STRAP) {
		return -EPERM; /* the PCB fixes it */
	}
	side_store(side);
	if (side == REMAPPR_SIDE_NONE) {
		side_inf_store(REMAPPR_SIDE_NONE, 0U); /* 0xFF clears the remembered side too */
	}
	K_SPINLOCK(&lock) {
		claim.side = side;
		claim.source = (side == REMAPPR_SIDE_NONE) ? REMAPPR_SIDE_SRC_NONE
							   : REMAPPR_SIDE_SRC_STORED;
		claim.flags &= REMAPPR_SIDE_FLAG_USB;
	}
	side_resolve(); /* no side: infer again at once */
	(void)remappr_node_bus_request_rehello();
	return 0;
}

/* Ruling 2026-11-19: a wired member stays in its cluster (a wire is enough,
 * Q2), so SPLIT needs the link down; then the member mints its own id. */
static int op_split(void *user, uint16_t short_id)
{
	struct remappr_cluster_ident me;

	ARG_UNUSED(user);
	remappr_cluster_ident_get(&me);
	if (!is_self(short_id)) {
		return -EINVAL;
	}
	if (me.locked) {
		return -EPERM;
	}
	if (any_link_up()) {
		return -EBUSY;
	}
	mint();
	return 0;
}

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_PEER)
static int op_peer_pair(void *user, uint8_t seconds)
{
	ARG_UNUSED(user);
	return remappr_peer_pair(seconds);
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FORGET)
static int op_forget(void *user, uint16_t short_id)
{
	ARG_UNUSED(user);
	return remappr_node_bus_forget_member(short_id);
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)
static int op_rekey(void *user)
{
	ARG_UNUSED(user);
	return remappr_node_bus_request_rekey();
}
#endif

static const struct remappr_control_cluster_ops cluster_ops = {
	.info = op_info,
	.members = op_members,
	.set_id = op_set_id,
	.set_side = op_set_side,
	.split = op_split,
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_RELAY)
	.relay = remappr_cluster_relay_op,
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_LATENCY)
	.latency = op_latency,
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_PEER)
	.peer_pair = op_peer_pair,
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)
	.rekey = op_rekey,
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FORGET)
	.forget = op_forget,
#endif
};

static void cluster_wire(struct remappr_control *c)
{
	remappr_control_set_cluster_ops(c, &cluster_ops, NULL);
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(cluster, cluster_wire);

#endif /* CONFIG_REMAPPR_CONTROL_NS_CLUSTER */

void remappr_cluster_hello_fill(struct remappr_hello *hello)
{
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
	hello->uid_len = REMAPPR_NODE_UID_LEN;
	(void)remappr_node_uid(hello->uid);
	hello->caps |= REMAPPR_NODE_CAP_CLUSTER_ID | REMAPPR_NODE_CAP_SIDE |
		       REMAPPR_NODE_CAP_SIDE_STATUS |
		       (IS_ENABLED(CONFIG_REMAPPR_CLUSTER_RELAY) ? REMAPPR_NODE_CAP_RUCP_RELAY : 0U);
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
