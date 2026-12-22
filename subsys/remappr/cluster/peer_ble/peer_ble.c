// Pattern check: no GoF pattern (-) — rejected — Bluetooth glue that applies the core's plan from one work item; adapters around Zephyr calls would add nothing.
/*
 * BLE peer link connection manager (docs/plans/universal-device-model.md §8.5, D6
 * BLE part 2b). Applies the plan of the pure core (lib/peer_ble) to the
 * Bluetooth stack:
 *
 * - the peer advert on its own advertising set, identity 0, the peer service
 *   UUID and this half's cluster id as service data;
 * - passive scanning, filtered in software (no filter accept list: host
 *   advertising owns it), then a connection at 7.5 ms, latency 0, 500 ms;
 * - the peripheral's filter on incoming connections and the duplicate rule;
 * - encryption (LE Secure Connections, Just Works), one bonded peer;
 * - the recorded role of the last link, in settings remappr/peer/ble.
 *
 * Every peer connection is identity 0 (a central always is, and the peer
 * advert uses it); host links are identity 1 and up (ble.c), so the
 * connection callbacks here ignore them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <remappr/cluster.h>
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/hid_sink.h>
#include <remappr/node_bus.h>
#include <remappr/host_link.h>
#endif
#include <remappr/peer.h>
#include <remappr/peer_ble.h>

LOG_MODULE_REGISTER(remappr_peer_ble, LOG_LEVEL_INF);

#define PEER_ID BT_ID_DEFAULT /* identity 0 is the peer link's (§8.5) */
#define TICK_MS 100

#if defined(CONFIG_BT_LL_SOFTDEVICE)
BUILD_ASSERT(CONFIG_BT_CTLR_SDC_PERIPHERAL_COUNT < CONFIG_BT_MAX_CONN,
	     "the BLE peer needs one central connection");
#endif

/* The peer service UUID, little-endian as on air (§8.5). */
static const uint8_t peer_uuid[16] = {BT_UUID_128_ENCODE(0x52504545, 0x5242, 0x4c45, 0x8a3d,
							 0x52454d415050)};

/* Settings record: the role of the last link (enum remappr_pble_role). */
#define REC_KEY "remappr/peer/ble"
struct peer_rec {
	uint8_t version;
	uint8_t last_role;
};

static struct remappr_pble core;
static K_MUTEX_DEFINE(core_lock);
static struct peer_rec rec_loaded;
static bool started;

/* The Bluetooth callbacks run on the BT RX thread and the plan on the system
 * workqueue: conn_lock guards the pointers and the pending advert, and no
 * Bluetooth call is made under it (an HCI round trip needs the RX thread). */
static struct k_spinlock conn_lock;
static struct bt_conn *peer_conn;
static struct bt_conn *connecting;
static bool pend;          /* a matching advert waits for tick_fn */
static bt_addr_le_t pend_addr;

static struct bt_le_ext_adv *adv_set;
static atomic_t adv_on;
static uint8_t scan_on; /* enum remappr_pble_scan running now (tick_fn only) */
static bt_addr_le_t bonded_addr;
static bool bonded;

static void tick_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(tick_work, tick_fn);

static void kick(void)
{
	(void)k_work_reschedule(&tick_work, K_NO_WAIT);
}

/* ---- settings ------------------------------------------------------------ */

static int rec_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	ARG_UNUSED(name);
	if (len != sizeof(rec_loaded)) {
		return -EINVAL;
	}
	return read_cb(cb_arg, &rec_loaded, sizeof(rec_loaded)) == sizeof(rec_loaded) ? 0 : -EIO;
}

SETTINGS_STATIC_HANDLER_DEFINE(remappr_peer_ble, REC_KEY, NULL, rec_set, NULL, NULL);

static void rec_store(uint8_t role)
{
	const struct peer_rec r = {.version = 1U, .last_role = role};
	const int err = settings_save_one(REC_KEY, &r, sizeof(r));

	if (err) {
		LOG_WRN("Role record not stored (%d)", err);
	}
}

/* ---- the bond ------------------------------------------------------------ */

static void bond_cb(const struct bt_bond_info *info, void *user)
{
	ARG_UNUSED(user);
	bt_addr_le_copy(&bonded_addr, &info->addr);
	bonded = true;
}

static void bond_reload(void)
{
	bonded = false;
	bt_foreach_bond(PEER_ID, bond_cb, NULL);
}

/* One bonded peer: a new pairing forgets the others. */
static void bond_forget_cb(const struct bt_bond_info *info, void *user)
{
	const bt_addr_le_t *keep = user;

	if (!bt_addr_le_eq(&info->addr, keep)) {
		(void)bt_unpair(PEER_ID, &info->addr);
		/* F7-Q7: the forgotten peer was a member (a no-op on a member). */
		(void)remappr_node_bus_request_rekey();
	}
}

/* ---- inputs to the core -------------------------------------------------- */

/* The cluster id pairing goes by, 0 = any half may pair. A half alone with an
 * id it minted itself is in no cluster yet: a removed member mints one, and by
 * it could never pair again. */
static uint64_t pair_cluster_id(void)
{
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
	return (me.id.source == REMAPPR_CLUSTER_ID_MINTED && remappr_cluster_member_count() == 0U)
		       ? 0U
		       : me.id.id;
}

/* A host link of this half's own (USB, BLE), not the cluster uplink. */
static bool own_host_link(void)
{
#if defined(CONFIG_REMAPPR_HOST_LINK)
	return remappr_host_link_own_ready();
#else
	return false;
#endif
}

/* ---- the pipe: the peer GATT service (part 3) ---------------------------- */

/* The node-bus byte stream: the peripheral notifies on UP, the central writes
 * DOWN without response, whichever half coordinates. Both need encryption. */
static const struct bt_uuid_128 svc_uuid = BT_UUID_INIT_128(BT_UUID_128_ENCODE(
	0x52504545, 0x5242, 0x4c45, 0x8a3d, 0x52454d415050));
static const struct bt_uuid_128 up_uuid = BT_UUID_INIT_128(BT_UUID_128_ENCODE(
	0x52504545, 0x5242, 0x4c45, 0x8a3e, 0x52454d415050));
static const struct bt_uuid_128 down_uuid = BT_UUID_INIT_128(BT_UUID_128_ENCODE(
	0x52504545, 0x5242, 0x4c45, 0x8a3f, 0x52454d415050));

static remappr_peer_ble_rx_fn rx_fn;
static atomic_t pipe_open;    /* central: our subscription to UP is in place */
static uint16_t down_handle;  /* central: the DOWN value handle */

static bool is_peer(const struct bt_conn *conn);

/* The peripheral asks per connection (bt_gatt_is_subscribed): a host link
 * could write this CCC too. */
static void up_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(value);
}

static void deliver(const uint8_t *data, size_t len)
{
	const remappr_peer_ble_rx_fn fn = rx_fn;

	if (fn != NULL && len != 0U) {
		fn(data, len);
	}
}

static ssize_t down_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			  uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(offset);
	ARG_UNUSED(flags);
	if (is_peer(conn)) {
		deliver(buf, len);
	}
	return len;
}

BT_GATT_SERVICE_DEFINE(remappr_peer_svc,
	BT_GATT_PRIMARY_SERVICE(&svc_uuid),
	BT_GATT_CHARACTERISTIC(&up_uuid.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL,
			       NULL, NULL),
	BT_GATT_CCC(up_ccc_changed, BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
	BT_GATT_CHARACTERISTIC(&down_uuid.uuid, BT_GATT_CHRC_WRITE_WITHOUT_RESP,
			       BT_GATT_PERM_WRITE_ENCRYPT, NULL, down_write, NULL));

#define UP_VALUE_ATTR (&remappr_peer_svc.attrs[2])

/* The pipe is open both ways on @p c: the central subscribed to UP. */
static bool pipe_ready(struct bt_conn *c, const struct bt_conn_info *info)
{
	/* The central needs DOWN found too: a bonded reconnect can report the UP
	 * subscription (auto-resubscribe) before discovery has run. */
	return (info->role == BT_CONN_ROLE_CENTRAL)
		       ? atomic_get(&pipe_open) != 0 && down_handle != 0U
		       : bt_gatt_is_subscribed(c, UP_VALUE_ATTR, BT_GATT_CCC_NOTIFY);
}

/* Central: MTU, then the DOWN and UP characteristics, then the subscription. */
static struct bt_gatt_exchange_params mtu_params;
static struct bt_gatt_discover_params disc_params;
static struct bt_gatt_subscribe_params sub_params;
static struct bt_gatt_discover_params ccc_disc_params;

static uint8_t up_notify(struct bt_conn *conn, struct bt_gatt_subscribe_params *params,
			 const void *data, uint16_t len)
{
	ARG_UNUSED(conn);
	if (data == NULL) {
		params->value_handle = 0U; /* unsubscribed */
		atomic_set(&pipe_open, 0);
		return BT_GATT_ITER_STOP;
	}
	deliver(data, len);
	return BT_GATT_ITER_CONTINUE;
}

static void subscribed(struct bt_conn *conn, uint8_t err, struct bt_gatt_subscribe_params *params)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	if (err) {
		LOG_WRN("Peer pipe not subscribed (%u)", err);
		return;
	}
	atomic_set(&pipe_open, 1);
	LOG_INF("Peer pipe open");
}

static uint8_t discovered(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  struct bt_gatt_discover_params *params)
{
	const struct bt_gatt_chrc *chrc;

	if (attr == NULL) {
		LOG_WRN("Peer service not found");
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		return BT_GATT_ITER_STOP;
	}
	chrc = attr->user_data;
	if (params->uuid == &down_uuid.uuid) {
		down_handle = chrc->value_handle;
		params->uuid = &up_uuid.uuid;
		/* UP precedes DOWN in the service table: search from the top. */
		params->start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
		(void)bt_gatt_discover(conn, params);
		return BT_GATT_ITER_STOP;
	}
	if (sub_params.value_handle == chrc->value_handle) {
		/* A bonded peer's subscription outlives the link and is written
		 * again on reconnect (BT_GATT_AUTO_RESUBSCRIBE): the pipe is open. */
		atomic_set(&pipe_open, 1);
		LOG_INF("Peer pipe open");
		return BT_GATT_ITER_STOP;
	}
	ccc_disc_params = (struct bt_gatt_discover_params){0}; /* else -EBUSY */
	sub_params = (struct bt_gatt_subscribe_params){
		.notify = up_notify,
		.subscribe = subscribed,
		.value_handle = chrc->value_handle,
		.ccc_handle = BT_GATT_AUTO_DISCOVER_CCC_HANDLE,
		.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE,
		.disc_params = &ccc_disc_params,
		.value = BT_GATT_CCC_NOTIFY,
	};
	const int err = bt_gatt_subscribe(conn, &sub_params);

	if (err != 0) {
		LOG_WRN("Peer pipe subscribe not sent (%d)", err);
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
	return BT_GATT_ITER_STOP;
}

static void mtu_done(struct bt_conn *conn, uint8_t err, struct bt_gatt_exchange_params *params)
{
	ARG_UNUSED(params);
	if (err) {
		LOG_WRN("Peer MTU exchange failed (%u)", err); /* the default MTU still works */
	}
	disc_params = (struct bt_gatt_discover_params){
		.uuid = &down_uuid.uuid,
		.func = discovered,
		.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE,
		.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE,
		.type = BT_GATT_DISCOVER_CHARACTERISTIC,
	};
	const int derr = bt_gatt_discover(conn, &disc_params);

	if (derr != 0) {
		/* A link with no pipe would stay up and silent: drop it, so the
		 * reconnect tries again. */
		LOG_WRN("Peer service discovery not sent (%d)", derr);
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
}

static void pipe_start_central(struct bt_conn *conn)
{
	mtu_params.func = mtu_done;
	if (bt_gatt_exchange_mtu(conn, &mtu_params) != 0) {
		mtu_done(conn, BT_ATT_ERR_UNLIKELY, &mtu_params);
	}
}

static bool is_peer(const struct bt_conn *conn)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	const bool yes = conn == peer_conn;

	k_spin_unlock(&conn_lock, key);
	return yes;
}

/* An attempt is in flight or the link is up. */
static bool conn_busy(void)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	const bool busy = connecting != NULL || peer_conn != NULL;

	k_spin_unlock(&conn_lock, key);
	return busy;
}

/* ---- advertising --------------------------------------------------------- */

static void adv_connected(struct bt_le_ext_adv *adv, struct bt_le_ext_adv_connected_info *info)
{
	ARG_UNUSED(adv);
	ARG_UNUSED(info);
	atomic_set(&adv_on, 0); /* a connectable set stops on a connection */
}

static const struct bt_le_ext_adv_cb adv_cbs = {
	.connected = adv_connected,
};

static int adv_create(void)
{
	struct bt_le_adv_param p = BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN,
							BT_GAP_ADV_FAST_INT_MIN_2,
							BT_GAP_ADV_FAST_INT_MAX_2, NULL);

	p.id = PEER_ID;
	return bt_le_ext_adv_create(&p, &adv_cbs, &adv_set);
}

static void adv_apply(bool want)
{
	if (want == (atomic_get(&adv_on) != 0) || adv_set == NULL) {
		return;
	}
	if (!want) {
		(void)bt_le_ext_adv_stop(adv_set);
		atomic_set(&adv_on, 0);
		return;
	}

	uint8_t svc[REMAPPR_PBLE_SVC_DATA_LEN];
	static const uint8_t flags = BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR;

	remappr_pble_svc_data(svc, peer_uuid, pair_cluster_id());

	const struct bt_data ad[] = {
		BT_DATA(BT_DATA_FLAGS, &flags, 1U),
		BT_DATA(BT_DATA_SVC_DATA128, svc, sizeof(svc)),
	};
	int err = bt_le_ext_adv_set_data(adv_set, ad, ARRAY_SIZE(ad), NULL, 0U);

	if (err == 0) {
		err = bt_le_ext_adv_start(adv_set, BT_LE_EXT_ADV_START_DEFAULT);
	}
	if (err) {
		LOG_WRN("Peer advert not started (%d)", err);
		return;
	}
	atomic_set(&adv_on, 1);
}

/* ---- scanning ------------------------------------------------------------ */

static bool ad_field(struct bt_data *data, void *user)
{
	struct remappr_pble_advert *a = user;
	uint64_t id;

	if (data->type != BT_DATA_SVC_DATA128 ||
	    !remappr_pble_svc_data_parse(data->data, data->data_len, peer_uuid, &id)) {
		return true;
	}
	a->peer_uuid = true;
	a->cluster_id = id;
	return false;
}

static void scan_stop(void)
{
	if (scan_on != REMAPPR_PBLE_SCAN_OFF) {
		(void)bt_le_scan_stop();
		scan_on = REMAPPR_PBLE_SCAN_OFF;
	}
}

/* tick_fn only: connect to the advert scan_cb matched. */
static void connect_pending(void)
{
	/* 7.5 ms, latency 0, 500 ms supervision timeout (§8.5). */
	static const struct bt_le_conn_param cp = BT_LE_CONN_PARAM_INIT(6, 6, 0, 50);
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	const bool go = pend && connecting == NULL && peer_conn == NULL;
	const bt_addr_le_t addr = pend_addr;
	struct bt_conn *c = NULL;
	int err;

	pend = false;
	k_spin_unlock(&conn_lock, key);
	if (!go) {
		return;
	}
	scan_stop(); /* the controller does not scan while it initiates */
	err = bt_conn_le_create(&addr, BT_CONN_LE_CREATE_CONN, &cp, &c);
	if (err) {
		LOG_WRN("Peer connection not started (%d)", err);
		return;
	}
	key = k_spin_lock(&conn_lock);
	connecting = c;
	k_spin_unlock(&conn_lock, key);
}

static void scan_cb(const bt_addr_le_t *addr, int8_t rssi, uint8_t adv_type,
		    struct net_buf_simple *buf)
{
	ARG_UNUSED(rssi);
	struct remappr_pble_advert a = {
		.bonded_addr = bonded && bt_addr_le_eq(addr, &bonded_addr),
	};
	k_spinlock_key_t key;
	bool match;

	if (adv_type != BT_GAP_ADV_TYPE_ADV_IND) {
		return;
	}
	bt_data_parse(buf, ad_field, &a);

	k_mutex_lock(&core_lock, K_FOREVER);
	match = remappr_pble_scan_match(&core, &a, k_uptime_get_32());
	k_mutex_unlock(&core_lock);
	if (!match) {
		return;
	}
	key = k_spin_lock(&conn_lock);
	if (!pend) {
		pend = true;
		bt_addr_le_copy(&pend_addr, addr);
	}
	k_spin_unlock(&conn_lock, key);
	kick();
}

static void scan_apply(uint8_t want)
{
	/* 60 ms interval; continuous in the pairing window, 30 ms when
	 * reconnecting (units of 0.625 ms). */
	struct bt_le_scan_param sp = {
		.type = BT_LE_SCAN_TYPE_PASSIVE,
		.options = BT_LE_SCAN_OPT_NONE,
		.interval = 96U,
		.window = (want == REMAPPR_PBLE_SCAN_PAIRING) ? 96U : 48U,
	};
	int err;

	if (want == scan_on || (want != REMAPPR_PBLE_SCAN_OFF && conn_busy())) {
		return;
	}
	scan_stop();
	if (want == REMAPPR_PBLE_SCAN_OFF) {
		return;
	}
	err = bt_le_scan_start(&sp, scan_cb);
	if (err) {
		LOG_WRN("Peer scan not started (%d)", err);
		return;
	}
	scan_on = want;
}

/* ---- the plan ------------------------------------------------------------ */

/* 0 .. YIELD_MS/2 from this half's identity address. Two halves that lose the
 * link together with the same last role would otherwise turn in step and could
 * start connecting to each other at the same moment every time (D6 BLE HIL
 * 2026-12-09); different periods drift apart. */
static uint32_t yield_skew(void)
{
	bt_addr_le_t own[CONFIG_BT_ID_MAX];
	size_t n = ARRAY_SIZE(own);
	uint32_t h = 0U;

	bt_id_get(own, &n);
	if (n > PEER_ID) {
		for (size_t i = 0; i < sizeof(own[PEER_ID].a.val); i++) {
			h = h * 31U + own[PEER_ID].a.val[i];
		}
	}
	return h % (CONFIG_REMAPPR_CLUSTER_BLE_PEER_YIELD_MS / 2U + 1U);
}

/* A reference to the peer link, or NULL. */
static struct bt_conn *peer_ref(void)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	struct bt_conn *c = (peer_conn != NULL) ? bt_conn_ref(peer_conn) : NULL;

	k_spin_unlock(&conn_lock, key);
	return c;
}

static void tick_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	struct remappr_pble_plan pl;
	uint8_t role;

	k_mutex_lock(&core_lock, K_FOREVER);
	remappr_pble_set_host(&core, own_host_link());
	remappr_pble_set_cluster_id(&core, pair_cluster_id());
	pl = remappr_pble_tick(&core, k_uptime_get_32());
	role = core.last_role;
	k_mutex_unlock(&core_lock);

	if (pl.store) {
		rec_store(role);
	}
	if (pl.drop_link) {
		struct bt_conn *c = peer_ref();

		if (c != NULL) {
			(void)bt_conn_disconnect(c, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
			bt_conn_unref(c);
		}
	}
	connect_pending();
	adv_apply(pl.adv != REMAPPR_PBLE_ADV_OFF && !conn_busy());
	scan_apply(pl.scan);
	(void)k_work_reschedule(&tick_work, K_MSEC(TICK_MS));
}

/* ---- connections --------------------------------------------------------- */

static bool peer_info(struct bt_conn *conn, struct bt_conn_info *info)
{
	return bt_conn_get_info(conn, info) == 0 && info->type == BT_CONN_TYPE_LE &&
	       info->id == PEER_ID;
}

/* The central's address of a peer link, for the duplicate rule. */
static void central_addr(const struct bt_conn_info *info, uint8_t out[6])
{
	bt_addr_le_t own[CONFIG_BT_ID_MAX];
	size_t n = ARRAY_SIZE(own);

	if (info->role != BT_CONN_ROLE_CENTRAL) {
		memcpy(out, info->le.dst->a.val, 6U);
		return;
	}
	bt_id_get(own, &n);
	memcpy(out, own[PEER_ID].a.val, 6U);
}

/* Two peer links (both halves scanned in the window): true when @p conn is
 * the one to drop. */
static bool loses_to_current(const struct bt_conn_info *info)
{
	struct bt_conn *cur = peer_ref();
	struct bt_conn_info ci;
	uint8_t a[6];
	uint8_t b[6];
	bool lose = false;

	if (cur == NULL) {
		return false;
	}
	if (peer_info(cur, &ci)) {
		central_addr(&ci, a);
		central_addr(info, b);
		lose = remappr_pble_dup_keep(a, b) == 0;
	}
	if (!lose) {
		(void)bt_conn_disconnect(cur, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
	bt_conn_unref(cur);
	return lose;
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	struct bt_conn_info info;
	struct bt_conn *old = NULL;
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	bool keep;

	if (conn == connecting) {
		old = connecting;
		connecting = NULL;
	}
	k_spin_unlock(&conn_lock, key);
	if (old != NULL) {
		bt_conn_unref(old);
		kick();
	}
	if (err || !peer_info(conn, &info)) {
		return; /* a failed attempt, or a host link (ble.c) */
	}
	if (info.role == BT_CONN_ROLE_PERIPHERAL) {
		k_mutex_lock(&core_lock, K_FOREVER);
		keep = remappr_pble_accept(&core, bonded && bt_addr_le_eq(info.le.dst, &bonded_addr),
					   k_uptime_get_32());
		k_mutex_unlock(&core_lock);
		if (!keep) {
			(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
			return;
		}
	}
	if (loses_to_current(&info)) {
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		return;
	}
	key = k_spin_lock(&conn_lock);
	old = peer_conn; /* the duplicate it replaces, already disconnecting */
	peer_conn = bt_conn_ref(conn);
	k_spin_unlock(&conn_lock, key);
	if (old != NULL) {
		bt_conn_unref(old);
	}
	if (info.role == BT_CONN_ROLE_CENTRAL) {
		(void)bt_conn_set_security(conn, BT_SECURITY_L2);
	}
	LOG_INF("Peer link connected (%s)",
		info.role == BT_CONN_ROLE_CENTRAL ? "central" : "peripheral");
}

static bool pairing_now(void)
{
	k_mutex_lock(&core_lock, K_FOREVER);
	const bool open = core.pairing;

	k_mutex_unlock(&core_lock);
	return open;
}

static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
{
	struct bt_conn_info info;

	if (!is_peer(conn) || !peer_info(conn, &info)) {
		return;
	}
	if (err || level < BT_SECURITY_L2) {
		LOG_WRN("Peer link not encrypted (%d)", err);
		if (pairing_now()) {
			/* The halves' bonds no longer match (one was factory reset).
			 * The user opened the window to pair: start clean, or every
			 * retry fails on the old key. */
			(void)bt_unpair(PEER_ID, info.le.dst);
			bond_reload();
			k_mutex_lock(&core_lock, K_FOREVER);
			remappr_pble_unbonded(&core);
			k_mutex_unlock(&core_lock);
			(void)remappr_node_bus_request_rekey(); /* F7-Q7: a replaced member */
			return; /* unpairing disconnects */
		}
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
		return;
	}
	k_mutex_lock(&core_lock, K_FOREVER);
	remappr_pble_link_up(&core, info.role == BT_CONN_ROLE_CENTRAL ? REMAPPR_PBLE_CENTRAL
								       : REMAPPR_PBLE_PERIPHERAL);
	k_mutex_unlock(&core_lock);
	if (info.role == BT_CONN_ROLE_CENTRAL) {
		pipe_start_central(conn);
	}
	kick();
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	const bool ours = conn == peer_conn;

	if (ours) {
		peer_conn = NULL;
	}
	k_spin_unlock(&conn_lock, key);
	if (!ours) {
		return;
	}
	bt_conn_unref(conn);
	atomic_set(&pipe_open, 0);
	down_handle = 0U;
	k_mutex_lock(&core_lock, K_FOREVER);
	remappr_pble_link_down(&core, k_uptime_get_32());
	k_mutex_unlock(&core_lock);
	LOG_INF("Peer link down (reason %u)", reason);
	kick();
}

/* Keep the 7.5 ms, latency 0 peer link (§8.5): the peripheral half would
 * otherwise move it to its host-link preferred parameters (peripheral latency
 * 30) through BT_GAP_AUTO_UPDATE_CONN_PARAMS (D6 BLE HIL 2026-12-09). */
static bool le_param_req(struct bt_conn *conn, struct bt_le_conn_param *param)
{
	ARG_UNUSED(param);
	return !is_peer(conn);
}

BT_CONN_CB_DEFINE(remappr_peer_ble_conn) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
	.le_param_req = le_param_req,
};

static void pairing_complete(struct bt_conn *conn, bool is_bonded)
{
	struct bt_conn_info info;

	if (!is_peer(conn) || !is_bonded || !peer_info(conn, &info)) {
		return;
	}
	bt_foreach_bond(PEER_ID, bond_forget_cb, (void *)info.le.dst);
	bond_reload();
	LOG_INF("Peer bonded");
}

static struct bt_conn_auth_info_cb auth_info = {
	.pairing_complete = pairing_complete,
};

/* ---- entry points -------------------------------------------------------- */

void remappr_peer_ble_set_rx(remappr_peer_ble_rx_fn fn)
{
	rx_fn = fn;
}

bool remappr_peer_ble_ready(void)
{
	struct bt_conn *c = peer_ref();
	struct bt_conn_info info;
	bool ready = false;

	if (c != NULL) {
		ready = core.linked && peer_info(c, &info) && pipe_ready(c, &info);
		bt_conn_unref(c);
	}
	return ready;
}

size_t remappr_peer_ble_chunk_max(void)
{
	struct bt_conn *c = peer_ref();
	size_t n = 0U;

	if (c != NULL) {
		n = bt_gatt_get_mtu(c) - 3U; /* the ATT header of a notify or write */
		bt_conn_unref(c);
	}
	return n;
}

int remappr_peer_ble_send(const uint8_t *data, size_t len)
{
	struct bt_conn *c = peer_ref();
	struct bt_conn_info info;
	int err = -ENOTCONN;

	if (c == NULL) {
		return err;
	}
	if (peer_info(c, &info) && pipe_ready(c, &info)) {
		err = (info.role == BT_CONN_ROLE_CENTRAL)
			      ? bt_gatt_write_without_response(c, down_handle, data, len, false)
			      : bt_gatt_notify(c, UP_VALUE_ATTR, data, len);
	}
	bt_conn_unref(c);
	return err;
}

int remappr_peer_pair(uint8_t seconds)
{
	if (!started) {
		return -ENODEV;
	}
	k_mutex_lock(&core_lock, K_FOREVER);
	remappr_pble_pair(&core, seconds, k_uptime_get_32());
	k_mutex_unlock(&core_lock);
	LOG_INF("Peer pairing %s", seconds != 0U ? "open" : "closed");
	kick();
	return 0;
}

int remappr_peer_forget(void)
{
	if (!started) {
		return -ENODEV;
	}
	/* Every bond on the peer identity is the peer's (§8.5); a connection to
	 * it drops with the bond. */
	int err = bt_unpair(PEER_ID, NULL);

	if (err != 0) {
		return err;
	}
	bond_reload();
	k_mutex_lock(&core_lock, K_FOREVER);
	remappr_pble_unbonded(&core);
	k_mutex_unlock(&core_lock);
	LOG_INF("Peer forgotten");
	kick();
	return 0;
}

void remappr_peer_ble_start(void)
{
	int err;

	if (started) {
		return;
	}
	err = adv_create();
	if (err) {
		LOG_ERR("Peer advertising set not created (%d)", err);
		return;
	}
	(void)bt_conn_auth_info_cb_register(&auth_info);
	bond_reload();

	const uint32_t yield_ms = CONFIG_REMAPPR_CLUSTER_BLE_PEER_YIELD_MS + yield_skew();

	k_mutex_lock(&core_lock, K_FOREVER);
	remappr_pble_init(&core, yield_ms, k_uptime_get_32());
	remappr_pble_restore(&core, bonded, rec_loaded.version == 1U ? rec_loaded.last_role : 0U);
	k_mutex_unlock(&core_lock);

	started = true;
	LOG_INF("BLE peer link up (%s)", bonded ? "bonded" : "not paired");
	kick();
}

#if !defined(CONFIG_REMAPPR_BLE)
/* No BLE host link: no ble.c to bring the stack up, so this half does. */
static int peer_ble_boot(void)
{
	int err = bt_enable(NULL);

	if (err) {
		LOG_ERR("Bluetooth not enabled (%d)", err);
		return 0;
	}
	(void)settings_load();
	remappr_peer_ble_start();
	return 0;
}

SYS_INIT(peer_ble_boot, APPLICATION, 90);
#endif
