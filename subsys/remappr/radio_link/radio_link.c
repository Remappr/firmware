/*
 * Remappr radio_link service (plan §13/§15, M7.4b): the Zephyr glue around
 * the pure device link core (lib/radio_link).
 *
 * One service thread owns the core (it is not thread-safe) and multiplexes
 * its two inputs: frames from the radio backend (queued from IRQ context)
 * and input/pairing requests from the application threads (queued through
 * the public API). Between events it sleeps exactly until the core's
 * next_wakeup() instant — a TDMA slot, a beacon listen, a scan dwell — and
 * lets service() emit the due work. Core actions fan out to the backend
 * (TX/retune), the settings-backed bond store, and the ready flag.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/app_loop.h> /* wake the run loop for a control frame */
#include <remappr/radio.h>
#include <remappr/radio_link.h>
#include <remappr/hid_report.h>
#include <remappr/node_election.h> /* enum remappr_node_role — PAIR_REQ role seed */
#if defined(CONFIG_REMAPPR_BATTERY_SVC)
#include <remappr/battery_svc.h>   /* §5.9 charge source for REPORT_BATTERY */
#endif

#include <remappr/radio_phy.h>
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif
#include <remappr/crypto_core.h> /* remappr_crypto_zeroize: LTK copies */

#include "bond_codec.h" /* BOND_BLOB_LEN[_V1] + bond_encode/bond_decode */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_radio_link, CONFIG_REMAPPR_RADIO_LINK_SVC_LOG_LEVEL);

#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
/* One record both peer roles read and write (peer_bond.h, §8.4). */
#include <remappr/node_bus.h> /* remappr_node_bus_ts_now: the beacon's clock */
#include <remappr/peer_bond.h>
#define BOND_TREE     REMAPPR_PEER_BOND_TREE
#else
#define BOND_TREE     "remappr/dev" /* blob schema: see bond_codec.h */
#endif
#define BOND_KEY      BOND_TREE "/bond"
/* The channels this node remembers about its dongle (remappr_link_chanmem);
 * kept with the bond and deleted with it. */
#define CHMEM_KEY     "remappr/dev/chmem"

/* Channels to hunt after the remembered ones: the board's channel seed, or the
 * shared default (REMAPPR_RADIO_CHANNEL_SEED_DEFAULT) the dongles start from. */
#define RADIO_CFG_NODE DT_NODELABEL(remappr_radio)
#if DT_NODE_HAS_PROP(RADIO_CFG_NODE, channel_seed)
static const uint8_t chan_seed[] = DT_PROP(RADIO_CFG_NODE, channel_seed);
#define CHAN_SEED       chan_seed
#define CHAN_SEED_COUNT ARRAY_SIZE(chan_seed)
#else
#define CHAN_SEED       NULL
#define CHAN_SEED_COUNT 0U
#endif

/* ---- event plumbing (IRQ + app threads -> service thread) ------------------- */

enum evt_type {
	EVT_RX = 0,
	EVT_KBD,
	EVT_MOUSE,
	EVT_CONSUMER,
	EVT_SYSTEM,
	EVT_PAIR,
	EVT_UNPAIR,
	EVT_CTRL_TX,
	EVT_SET_ROLE,
	EVT_SETTINGS, /* wake only: the loop applies settings_dirty */
	EVT_GAMEPAD,
	EVT_SLEEP, /* power listener: SLEEP */
	EVT_WAKE,  /* power listener: back above SLEEP */
	EVT_KBD_EXT, /* usages 0x78..0xA7 (KBD_EXT) */
	EVT_SUSPEND, /* ESB peer: the hub role takes the radio */
	EVT_RESUME,  /* ESB peer: the device role has it back */
};

/* What this image pairs as (Kconfig choice REMAPPR_RADIO_DEVICE_TYPE). */
#if defined(CONFIG_REMAPPR_RADIO_DEVICE_MOUSE)
#define NODE_DEVICE_TYPE REMAPPR_RADIO_DEV_MOUSE
#elif defined(CONFIG_REMAPPR_RADIO_DEVICE_JOYSTICK)
#define NODE_DEVICE_TYPE REMAPPR_RADIO_DEV_JOYSTICK
#else
#define NODE_DEVICE_TYPE REMAPPR_RADIO_DEV_KEYBOARD
#endif

struct evt {
	uint8_t type;
	uint8_t len;
	/* EVT_RX: when the radio handed the frame over. The core anchors the
	 * dongle's clock on a beacon's arrival, and this thread may reach a
	 * queued frame milliseconds later (a TX in flight, a flash stall). */
	uint32_t at_us;
	union {
		uint8_t data[REMAPPR_RADIO_PKT_MAX];
		uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];
		uint8_t kbd_ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD];
		struct remappr_radio_mouse mouse;
		uint8_t gamepad[REMAPPR_RADIO_GAMEPAD_PAYLOAD];
		uint16_t consumer;
		uint8_t system;
		bool arm;
	} u;
};

K_MSGQ_DEFINE(evt_q, sizeof(struct evt), 16, 4);

/* A received frame this late off the queue is logged (debug): the thread fell
 * behind the radio. Its arrival time is used either way. */
#define RX_LAG_LOG_US 1000U

/* A requested unpair waits for the control reply that answers it: at least
 * UNPAIR_MIN_US, at most UNPAIR_MAX_US, looking every UNPAIR_POLL_US. */
#define UNPAIR_MIN_US  20000U
#define UNPAIR_MAX_US  500000U
#define UNPAIR_POLL_US 5000U
static bool unpair_wanted;
static uint32_t unpair_asked_us;

/* Inbound control frames (RUCP §6 relay), service thread -> dispatch loop. One
 * decrypted 0xE2 frame per slot; the dispatch loop drains via poll_ctrl(). */
struct ctrl_frame {
	uint8_t len;
	uint8_t data[REMAPPR_RADIO_CTRL_MAX];
};

K_MSGQ_DEFINE(ctrl_rx_q, sizeof(struct ctrl_frame), 4, 4);

static struct remappr_link link; /* service-thread-owned */
static atomic_t link_ready;
/* Cross-thread snapshot of our own RUCP §6 short-id. The service thread owns
 * `link`; the control path (§19 handshake, another thread) must not read its
 * bond directly, so we mirror the value here whenever the bond changes —
 * exactly as link_ready mirrors the link state. 0 = unbonded/unassigned. */
static atomic_t self_short_id;
/* Optional push forwarder for inbound control frames (remappr_radio_set_ctrl_rx_cb);
 * NULL = the polled ctrl_rx_q. Set from another thread, read on the service one. */
static atomic_ptr_t ctrl_rx_cb;
/* The relay counters (relay_stats.h) for the drops in this file: a received
 * frame lost to a full evt_q (IRQ side), a request lost to a full ctrl_rx_q,
 * a reply lost to a full evt_q (caller's thread). The core counts the rest. */
static atomic_t stat_rx_evt_full;
static atomic_t stat_rx_q_full;
static atomic_t stat_tx_q_full;

/* Radio settings (TBL_RADIO). remappr_radio_apply_settings() stores them from
 * any thread and raises settings_dirty; the service thread applies the latest
 * copy, so a full event queue can delay an update but never lose it. */
static struct k_spinlock settings_lock;
static struct remappr_radio_settings settings;
static atomic_t settings_dirty;
/* An explicit remappr_radio_pair() / _unpair() stands until the bond changes;
 * the config's auto-pair never overrides it (service-thread owned). */
static bool pair_user_set;

#if defined(CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE)
/* Service-thread-owned: true while the hub role has the radio. */
static bool suspended;
static K_SEM_DEFINE(suspend_done, 0, 1);
#endif

/* Keyboard state, owned by the caller's thread (single writer, as hid/ble). */
static struct remappr_kbd_state kbd_state;

static uint32_t now_us(void);

static void backend_rx(const uint8_t *data, uint8_t len)
{
	struct evt e = { .type = EVT_RX, .len = len, .at_us = now_us() };

	if (len > sizeof(e.u.data)) {
		return;
	}
	memcpy(e.u.data, data, len);

	if (k_msgq_put(&evt_q, &e, K_NO_WAIT) != 0) {
		atomic_inc(&stat_rx_evt_full);
		LOG_WRN("Event queue full, frame dropped");
	}
}

/* ---- bond persistence (§17 key storage at rest) ------------------------------ */
/* The blob codec (bond_encode/bond_decode) lives in bond_codec.h so it stays
 * pure and unit-testable on native_sim; this file owns the NVS glue. */

struct bond_load_ctx {
	struct remappr_link_bond *bond;
	bool found;
};

#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
static int bond_load_cb(const char *key, size_t len,
			settings_read_cb read_cb, void *cb_arg, void *param)
{
	struct bond_load_ctx *ctx = param;
	uint8_t blob[REMAPPR_PEER_BOND_LEN];
	struct remappr_peer_bond pb;

	if (key == NULL || strcmp(key, "bond") != 0 || len != sizeof(blob)) {
		return 0;
	}
	if (read_cb(cb_arg, blob, len) == (ssize_t)len &&
	    remappr_peer_bond_decode(blob, len, &pb)) {
		remappr_peer_bond_to_link(&pb, NODE_DEVICE_TYPE, ctx->bond);
		ctx->found = true;
	}
	remappr_crypto_zeroize(&pb, sizeof(pb));
	remappr_crypto_zeroize(blob, sizeof(blob)); /* held the LTK */
	return 0;
}
#else
static int bond_load_cb(const char *key, size_t len,
			settings_read_cb read_cb, void *cb_arg, void *param)
{
	struct bond_load_ctx *ctx = param;
	uint8_t blob[BOND_BLOB_LEN];

	/* Accept v2 (with short_id) and the older v1 blob (without it). */
	if (key == NULL || strcmp(key, "bond") != 0 ||
	    (len != BOND_BLOB_LEN && len != BOND_BLOB_LEN_V1)) {
		return 0;
	}
	if (read_cb(cb_arg, blob, len) != (ssize_t)len) {
		remappr_crypto_zeroize(blob, sizeof(blob));
		return 0;
	}
	if (bond_decode(blob, len, ctx->bond)) {
		ctx->found = true;
	} else {
		/* Corrupt (pipe outside 1..7): boot unpaired rather than restore it. */
		LOG_WRN("Stored bond has invalid pipe %u — ignored", ctx->bond->link.pipe);
		remappr_crypto_zeroize(ctx->bond, sizeof(*ctx->bond));
	}
	remappr_crypto_zeroize(blob, sizeof(blob)); /* held the LTK */
	return 0;
}
#endif

/* ---- remembered channels --------------------------------------------------------- */

/* Channel memory as last saved / waiting to be saved (see chmem_store()). */
static struct k_spinlock chmem_lock;
static uint8_t chmem_pending[REMAPPR_LINK_CHANMEM_LEN];
static int chmem_pending_len;
static uint8_t chmem_saved[REMAPPR_LINK_CHANMEM_LEN];
static int chmem_saved_len;

static int chmem_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			 void *cb_arg, void *param)
{
	struct remappr_link_chanmem *mem = param;
	uint8_t blob[REMAPPR_LINK_CHANMEM_LEN];

	if (key == NULL || strcmp(key, "chmem") != 0 || len != sizeof(blob) ||
	    read_cb(cb_arg, blob, len) != (ssize_t)len) {
		return 0;
	}
	if (remappr_link_chanmem_decode(blob, len, mem) != REMAPPR_RP_OK) {
		LOG_WRN("Stored channels unreadable — hunting from the seed");
		memset(mem, 0, sizeof(*mem));
		return 0;
	}
	memcpy(chmem_saved, blob, len); /* what flash holds: no rewrite of it */
	chmem_saved_len = (int)len;
	return 0;
}

/* The hop map comes from beacons, which are not authenticated, so a map that
 * keeps changing must not turn into a flash write each time, and a flash write
 * must not stall the link thread (it times the radio). The link thread only
 * encodes the memory; a work item saves the newest one once the map has been
 * stable for a while, and only when it differs from what flash holds. */

static void chmem_save_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	uint8_t blob[REMAPPR_LINK_CHANMEM_LEN];
	k_spinlock_key_t key = k_spin_lock(&chmem_lock);
	int n = chmem_pending_len;
	const bool same = n > 0 && n == chmem_saved_len &&
			  memcmp(chmem_pending, chmem_saved, (size_t)n) == 0;

	memcpy(blob, chmem_pending, sizeof(blob));
	k_spin_unlock(&chmem_lock, key);
	if (n <= 0 || same) {
		return;
	}

	int err = settings_save_one(CHMEM_KEY, blob, (size_t)n);

	if (err) {
		LOG_WRN("Channel memory store failed (%d)", err);
		return;
	}
	key = k_spin_lock(&chmem_lock);
	memcpy(chmem_saved, blob, (size_t)n);
	chmem_saved_len = n;
	k_spin_unlock(&chmem_lock, key);
}

static K_WORK_DELAYABLE_DEFINE(chmem_save_work, chmem_save_work_fn);

static void chmem_store(void)
{
	uint8_t blob[REMAPPR_LINK_CHANMEM_LEN];
	int n = remappr_link_chanmem_encode(remappr_link_chanmem(&link), blob, sizeof(blob));

	if (n < 0) {
		LOG_WRN("Channel memory encode failed (%d)", n);
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&chmem_lock);

	memcpy(chmem_pending, blob, (size_t)n);
	chmem_pending_len = n;
	k_spin_unlock(&chmem_lock, key);
	(void)k_work_reschedule(&chmem_save_work,
				K_MSEC(CONFIG_REMAPPR_RADIO_CHMEM_SAVE_DELAY_MS));
}

/* The bond is gone: what we remembered about its dongle goes too. */
static void chmem_forget(void)
{
	/* _sync: a save already running would write the old memory back after
	 * the delete below, so a forgotten bond would keep its channels. Rare
	 * (an unpair), so waiting out one flash write here is fine. */
	struct k_work_sync sync;

	(void)k_work_cancel_delayable_sync(&chmem_save_work, &sync);

	k_spinlock_key_t key = k_spin_lock(&chmem_lock);

	chmem_pending_len = 0;
	chmem_saved_len = 0;
	k_spin_unlock(&chmem_lock, key);

	int err = settings_delete(CHMEM_KEY);

	if (err) {
		LOG_WRN("Channel memory delete failed (%d)", err);
	}
}

#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
static int bond_store(const struct remappr_link_bond *b)
{
	struct remappr_peer_bond pb;
	uint8_t blob[REMAPPR_PEER_BOND_LEN];

	remappr_peer_bond_from_link(b, link.cfg.device_id, &pb);
	remappr_peer_bond_encode(&pb, blob);

	int err = settings_save_one(BOND_KEY, blob, sizeof(blob));

	remappr_crypto_zeroize(&pb, sizeof(pb));
	remappr_crypto_zeroize(blob, sizeof(blob)); /* held the LTK */
	return err;
}
#else
static int bond_store(const struct remappr_link_bond *b)
{
	uint8_t blob[BOND_BLOB_LEN];

	bond_encode(b, blob);

	int err = settings_save_one(BOND_KEY, blob, sizeof(blob));

	remappr_crypto_zeroize(blob, sizeof(blob)); /* held the LTK */
	return err;
}
#endif

/* ---- core action fan-out -------------------------------------------------------- */

static uint32_t now_us(void);
static void auto_pair_sync(void);

/* Wake-to-first-ACKed-uplink time, logged once per wake (0 = not measuring). */
static uint32_t wake_at_us;

static void execute_actions(int acts, const struct remappr_link_out *out)
{
	int err;

	if (acts <= 0) {
		return;
	}

	if (acts & REMAPPR_LINK_ACT_TX) {
		err = remappr_phy_dev.tx(out->tx_pipe, out->tx_channel,
					 out->tx, out->tx_len);
		if (err == REMAPPR_PHY_TX_ACKED) {
			/* Bonded uplink HW-ACKed: the dongle heard us this instant.
			 * Feed it back as a liveness proof so beacon supervision
			 * survives our own-TX deaf windows (§15). The pipe guard
			 * keeps this correct even if a backend ever ACKs pipe 0. */
			if (out->tx_pipe != REMAPPR_RADIO_PIPE_PAIRING) {
				remappr_link_tx_acked(&link, now_us());
			}
			if (wake_at_us != 0U) {
				LOG_INF("Awake: first uplink ACKed %u us after the wake",
					now_us() - wake_at_us);
				wake_at_us = 0U;
			}
		} else if (err == -EIO) {
			/* Sent, no ACK after retransmits: expected/benign on loss.
			 * Feed the failed channel to §16 adaptation so the dongle can
			 * swap it out (bonded uplinks only — a pairing-pipe miss is a
			 * cold-scan artifact, not a hop-map channel-quality verdict). */
			if (out->tx_pipe != REMAPPR_RADIO_PIPE_PAIRING) {
				remappr_link_note_tx_fail(&link, out->tx_channel);
			}
			LOG_DBG("Uplink not ACKed");
		} else if (err < 0) {
			LOG_WRN("TX failed (%d)", err);
		}
	}
	if (acts & REMAPPR_LINK_ACT_BOND_STORE) {
		err = bond_store(&out->bond);
		if (err) {
			LOG_ERR("Bond store failed (%d)", err);
		}
		err = remappr_phy_dev.set_bond(&out->bond.link);
		if (err) {
			LOG_ERR("Bond address program failed (%d)", err);
		}
		/* Publish our own short-id for cross-thread readers (§19). */
		atomic_set(&self_short_id, out->bond.short_id);
		LOG_INF("Paired (pipe %u, proto v%u)", out->bond.link.pipe,
			out->bond.version);
	}
	if (acts & REMAPPR_LINK_ACT_BOND_CLEAR) {
		/* The core forgot its bond and re-armed (sustained resume failure while
		 * synced, or a dongle REVOKE — §17 re-pair): drop the persisted bond and
		 * the cross-thread snapshots so a reboot can't resurrect the stale bond.
		 * The core is already UNPAIRED+want_pair and pairs fresh on the next
		 * open window (same end state as EVT_UNPAIR, minus the API call). */
		err = settings_delete(BOND_KEY);
		if (err) {
			LOG_WRN("Bond delete failed (%d)", err);
		}
		chmem_forget();
		atomic_set(&self_short_id, 0);
		atomic_set(&link_ready, 0);
		LOG_INF("Bond cleared — re-armed for a fresh pair");
		/* The core re-armed on its own; from here the config's auto-pair
		 * decides, as for a factory-new node. */
		pair_user_set = false;
		auto_pair_sync();
	}
	if (acts & REMAPPR_LINK_ACT_CHMEM_STORE) {
		chmem_store();
	}
	if (acts & REMAPPR_LINK_ACT_STATE) {
		enum remappr_link_state s = remappr_link_state_get(&link);

		atomic_set(&link_ready, s == REMAPPR_LINK_LINKED ? 1 : 0);
		LOG_INF("Link state: %d", s);
	}
	if (acts & REMAPPR_LINK_ACT_LISTEN) {
		err = remappr_phy_dev.listen(out->listen_channel);
		if (err) {
			LOG_WRN("Retune failed (%d)", err);
		}
	}
	if (acts & REMAPPR_LINK_ACT_CTRL_RX) {
		/* A decrypted app->node control frame (RUCP §6): hand it to the
		 * dispatch loop, which answers via remappr_radio_send_ctrl_reply() —
		 * or push it to a registered forwarder (remappr_radio_set_ctrl_rx_cb). */
		remappr_radio_ctrl_rx_cb cb = (remappr_radio_ctrl_rx_cb)atomic_ptr_get(&ctrl_rx_cb);
		struct ctrl_frame f = { .len = out->ctrl_len };

		if (cb != NULL) {
			cb(out->ctrl, out->ctrl_len);
		} else if (out->ctrl_len <= sizeof(f.data)) {
			memcpy(f.data, out->ctrl, out->ctrl_len);
			if (k_msgq_put(&ctrl_rx_q, &f, K_NO_WAIT) != 0) {
				atomic_inc(&stat_rx_q_full);
				LOG_WRN("Control RX queue full, frame dropped");
			}
			remappr_app_loop_wake(); /* served by the run loop */
		}
	}
}

/* ---- service thread ----------------------------------------------------------------- */

static uint32_t now_us(void)
{
	return (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

/* Wake the link for @p type if it sleeps: input wakes it at once (the power
 * service catches up on its own work item), then the input goes out in the next
 * owner slot on the predicted channel. */
static void wake_for(uint8_t type)
{
	static const bool wakes[] = {
		[EVT_KBD] = true, [EVT_KBD_EXT] = true, [EVT_MOUSE] = true, [EVT_CONSUMER] = true,
		[EVT_SYSTEM] = true, [EVT_GAMEPAD] = true, [EVT_WAKE] = true,
		[EVT_CTRL_TX] = true,
	};
	struct remappr_link_out out;

	if (type >= ARRAY_SIZE(wakes) || !wakes[type] || !remappr_link_asleep(&link)) {
		return;
	}
	wake_at_us = now_us();
	execute_actions(remappr_link_wake(&link, now_us(), &out), &out);
}

#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
/* The last peer beacon (§8.4 time base): its epoch, the coordinator's node-bus
 * clock, and when it reached this node, on this node's node-bus clock. */
static struct k_spinlock beacon_lock;
static uint32_t beacon_epoch;
static uint32_t beacon_at;
static bool beacon_seen;

/* After a frame the core took: keep it if it was a new beacon. */
static void beacon_note(uint32_t rx_at_us)
{
	if (!link.synced || (beacon_seen && link.beacon_epoch == beacon_epoch)) {
		return;
	}
	/* The hand-over time, moved from the link's clock to the node bus's. */
	const uint32_t at = remappr_node_bus_ts_now() - (now_us() - rx_at_us);

	K_SPINLOCK(&beacon_lock) {
		beacon_epoch = link.beacon_epoch;
		beacon_at = at;
		beacon_seen = true;
	}
}

int remappr_radio_beacon_time(uint32_t *epoch_us, uint32_t *at_us)
{
	int rc = -ENODATA;

	K_SPINLOCK(&beacon_lock) {
		if (beacon_seen) {
			*epoch_us = beacon_epoch;
			*at_us = beacon_at;
			rc = 0;
		}
	}
	return rc;
}

/* Back from the hub role, which may have paired meanwhile: take the shared bond
 * as stored now and start over from it. The config (tuning, role) stays; the
 * sessions were dead anyway, the other half having been a device. */
static void bond_reload(void)
{
	struct remappr_link_bond bond;
	struct bond_load_ctx ctx = {.bond = &bond};
	const struct remappr_link_config cfg = link.cfg;

	(void)settings_load_subtree_direct(BOND_TREE, bond_load_cb, &ctx);
	remappr_link_reset(&link);
	if (remappr_link_init(&link, &cfg, ctx.found ? &bond : NULL) != REMAPPR_RP_OK) {
		LOG_ERR("Link core re-init failed");
	}
	if (ctx.found && remappr_phy_dev.set_bond(&bond.link) != 0) {
		LOG_ERR("Bond address program failed");
	}
	remappr_crypto_zeroize(&bond, sizeof(bond));
	atomic_set(&self_short_id, remappr_link_self_short_id(&link));
	atomic_set(&link_ready, 0);
	auto_pair_sync();
}
#endif

#if defined(CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE)
/* @return true when @p e was a suspend/resume or arrived while suspended. */
static bool suspend_event(const struct evt *e)
{
	struct remappr_link_out out;

	if (e->type == EVT_SUSPEND) {
		suspended = true;
		remappr_link_sleep(&link);
		atomic_set(&link_ready, 0); /* parked: the peer port reads it as gone */
		if (remappr_phy_dev.sleep != NULL) {
			(void)remappr_phy_dev.sleep();
		}
		k_sem_give(&suspend_done);
		return true;
	}
	if (e->type == EVT_RESUME) {
		int err = remappr_phy_dev.init(backend_rx);

		if (err) {
			LOG_ERR("Device PHY re-init failed (%d)", err);
		}
#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
		bond_reload();
#endif
		suspended = false;
		wake_at_us = now_us();
		execute_actions(remappr_link_wake(&link, now_us(), &out), &out);
		k_sem_give(&suspend_done);
		return true;
	}
	return suspended; /* the hub has the radio: nothing reaches it */
}
#endif

static void handle_event(const struct evt *e)
{
	struct remappr_link_out out;
	int acts = 0;

#if defined(CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE)
	if (suspend_event(e)) {
		return;
	}
#endif
	wake_for(e->type);
#if defined(CONFIG_REMAPPR_RADIO_PEER_AGE)
	remappr_link_input_at(&link, e->at_us); /* read only by the input cases */
#endif
	switch (e->type) {
	case EVT_SLEEP:
		remappr_link_sleep(&link);
		if (remappr_phy_dev.sleep != NULL) {
			(void)remappr_phy_dev.sleep();
		}
		LOG_DBG("Radio asleep");
		return;
	case EVT_WAKE:
		return; /* wake_for did it */
	case EVT_RX: {
		const uint32_t lag_us = now_us() - e->at_us;

		if (lag_us > RX_LAG_LOG_US) {
			LOG_DBG("Frame %u us late", lag_us);
		}
		acts = remappr_link_rx(&link, e->u.data, e->len, e->at_us, &out);
		if (acts < 0) {
			LOG_DBG("Frame rejected (%d)", acts);
			return;
		}
#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
		beacon_note(e->at_us);
#endif
		execute_actions(acts, &out);
		if ((acts & REMAPPR_LINK_ACT_BOND_STORE) != 0) {
			/* The persisted copy is written; don't leave the LTK on
			 * this stack frame (the core keeps its own for resume). */
			remappr_crypto_zeroize(out.bond.ltk, sizeof(out.bond.ltk));
		}
		return;
	}
	case EVT_KBD:
		(void)remappr_link_input_kbd(&link, e->u.nkro);
		return;
	case EVT_KBD_EXT:
		(void)remappr_link_input_kbd_ext(&link, e->u.kbd_ext);
		return;
	case EVT_MOUSE:
		(void)remappr_link_input_mouse(&link, &e->u.mouse);
		return;
#if defined(CONFIG_REMAPPR_RADIO_DEVICE_JOYSTICK)
	case EVT_GAMEPAD:
		(void)remappr_link_input_gamepad(&link, e->u.gamepad);
		return;
#endif
	case EVT_CONSUMER:
		(void)remappr_link_input_consumer(&link, e->u.consumer);
		return;
	case EVT_SYSTEM:
		(void)remappr_link_input_system(&link, e->u.system);
		return;
	case EVT_PAIR:
		pair_user_set = true;
		(void)remappr_link_pair_start(&link, e->u.arm);
		return;
	case EVT_UNPAIR:
		/* Held until the control reply is out (unpair_service): asked
		 * over the relay, the reply queues right behind this event and
		 * needs the session the unpair ends. */
		unpair_wanted = true;
		unpair_asked_us = now_us();
		return;
	case EVT_CTRL_TX: {
		/* Seal + STAGE the dispatch loop's 0xE2 reply (RUCP §6); the service
		 * call below TXes it in our input-owner slot so the dongle is listening
		 * and ACKs it (an off-slot send deafens the beacon and flaps the link).
		 * Returns OK (staged; a FRAG follow-on queues behind the in-flight frame)
		 * or a negative err (FRAG ring full / no session / oversize) — no TX
		 * action is emitted here. */
		int acts = remappr_link_send_ctrl(&link, e->u.data, e->len,
						  now_us(), &out);

		if (acts < 0) {
			LOG_WRN("Control reply staging failed (%d)", acts);
			return;
		}
		execute_actions(acts, &out);
		return;
	}
	case EVT_SET_ROLE: {
		/* §5 live role: the election bit replaces the MAIN/FOLLOWER
		 * position while the seeded output bits (USB/RADIO/ROUTER) are
		 * preserved — the election says WHERE this node stands, not what
		 * it outputs. Queues a REPORT_ROLE uplink for the next slot. */
		uint8_t position = (uint8_t)(REMAPPR_ROLE_STANDALONE_MAIN |
					     REMAPPR_ROLE_CLUSTER_MAIN |
					     REMAPPR_ROLE_FOLLOWER);
		uint8_t outputs = link.cfg.node_role & (uint8_t)~position;

		remappr_link_set_role(&link, outputs | (e->u.system & position));
		return;
	}
	default:
		return;
	}
}

static struct remappr_radio_settings settings_snapshot(void)
{
	k_spinlock_key_t key = k_spin_lock(&settings_lock);
	struct remappr_radio_settings s = settings;

	k_spin_unlock(&settings_lock, key);
	return s;
}

static bool auto_pair_wanted(const struct remappr_radio_settings *s)
{
	if ((s->set & REMAPPR_RADIO_SET_AUTO_PAIR) != 0U) {
		return s->auto_pair;
	}
	return IS_ENABLED(CONFIG_REMAPPR_RADIO_AUTOPAIR);
}

/* Arm or disarm pairing to match auto-pair while unbonded, unless an explicit
 * request stands. Disarming aborts a half-done handshake, so only touch the
 * core when the state actually differs. */
static void auto_pair_sync(void)
{
	struct remappr_radio_settings s = settings_snapshot();
	bool arm = auto_pair_wanted(&s);

	if (link.bonded || pair_user_set || link.want_pair == arm) {
		return;
	}
	(void)remappr_link_pair_start(&link, arm);
	LOG_INF("Auto-pair %s", arm ? "armed" : "disarmed");
}

/* Service thread: put the latest radio settings into the core. Unset fields
 * are zero, which set_tuning maps to the defaults. */
static void settings_apply(void)
{
	struct remappr_radio_settings s = settings_snapshot();

	remappr_link_set_tuning(&link, (uint32_t)s.keepalive_ms * 1000U,
				(uint32_t)s.beacon_loss_ms * 1000U,
				s.input_repeats);
	auto_pair_sync();
	LOG_INF("Radio settings: keepalive %u ms, beacon loss %u ms, %u repeats, "
		"auto-pair %s",
		link.cfg.kbd_tx.keepalive_us / 1000U, link.cfg.beacon_loss_us / 1000U,
		link.cfg.input_repeats, auto_pair_wanted(&s) ? "on" : "off");
}

#if defined(CONFIG_REMAPPR_BATTERY_SVC)
/* §5.9 battery: the battery service hands each reading over (its listener runs
 * on the system work queue); the link thread queues it as a REPORT_BATTERY
 * uplink for the dongle's node directory, the only source it has. Every
 * reading is sent, unchanged ones too, which repairs a dongle that restarted.
 * Packed as bit16 = new | flags << 8 | soc. */
#define BATT_NEW BIT(16)
static atomic_t battery_word;

static void battery_reading(const struct remappr_battery_reading *r)
{
	atomic_set(&battery_word,
		   (atomic_val_t)(BATT_NEW |
				  ((r->charging ? REMAPPR_BATTERY_FLAG_CHARGING : 0U) << 8) |
				  r->soc_percent));
}

REMAPPR_BATTERY_LISTENER_DEFINE(radio_link_battery, .reading = battery_reading);

static void battery_service(void)
{
	const uint32_t w = (uint32_t)atomic_and(&battery_word, ~(atomic_val_t)BATT_NEW);

	if ((w & BATT_NEW) != 0U) {
		remappr_link_set_battery(&link, (uint8_t)w, (uint8_t)(w >> 8));
	}
}
#endif

/* Forget this dongle (P1): drop the bond in RAM, at rest, and the cross-thread
 * snapshots, then re-arm for a fresh pair. The core is back to
 * UNPAIRED+want_pair and the service loop resumes scanning; the next PAIR_OPEN
 * beacon bonds us to the new dongle. */
static void unpair_now(void)
{
	int err = remappr_link_unpair(&link);

	if (err != REMAPPR_RP_OK) {
		LOG_WRN("Unpair failed (%d)", err);
		return;
	}
	pair_user_set = true;
	err = settings_delete(BOND_KEY);
	if (err) {
		LOG_WRN("Bond delete failed (%d)", err);
	}
	chmem_forget();
	atomic_set(&self_short_id, 0);
	atomic_set(&link_ready, 0);
	LOG_INF("Unpaired — armed for a fresh pair");
}

/* A requested unpair, once the control reply staged after it has gone out
 * (ACKed) or UNPAIR_MAX_US have passed; never before UNPAIR_MIN_US, so a reply
 * still queued behind the request gets staged first. */
static void unpair_service(uint32_t now)
{
	const uint32_t waited = now - unpair_asked_us;
	const bool reply_out = link.ctrl_pend_len == 0U && link.ctrl_q_count == 0U;

	if (!unpair_wanted || waited < UNPAIR_MIN_US ||
	    (!reply_out && waited < UNPAIR_MAX_US)) {
		return;
	}
	unpair_wanted = false;
	unpair_now();
}

static void link_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		uint32_t now = now_us();
		uint32_t at = now;

		(void)remappr_link_next_wakeup(&link, now, &at);

		int32_t delta = (int32_t)(at - now);

		if (unpair_wanted && delta > (int32_t)UNPAIR_POLL_US) {
			delta = (int32_t)UNPAIR_POLL_US; /* look again for the reply */
		}
		k_timeout_t timeout = (delta <= 0) ? K_NO_WAIT : K_USEC(delta);
		struct evt e;

		if (k_msgq_get(&evt_q, &e, timeout) == 0) {
			handle_event(&e);
		}
		if (atomic_cas(&settings_dirty, 1, 0)) {
			settings_apply();
		}

#if defined(CONFIG_REMAPPR_BATTERY_SVC)
		/* Before service(), so a fresh reading can drain in this pass. */
		battery_service();
#endif

#if defined(CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE)
		if (suspended) {
			continue; /* asleep: next_wakeup is far off, events still come */
		}
#endif
		struct remappr_link_out out;
		int acts = remappr_link_service(&link, now_us(), &out);

		if (acts < 0) {
			LOG_WRN("service error (%d)", acts);
			continue;
		}
		execute_actions(acts, &out);
		unpair_service(now_us());
	}
}

K_THREAD_STACK_DEFINE(link_stack, CONFIG_REMAPPR_RADIO_LINK_SVC_STACK_SIZE);
static struct k_thread link_thread;

#if defined(CONFIG_REMAPPR_POWER)
/* SLEEP turns the radio off (the session stays); any lighter level wakes it. */
static void power_changed(enum remappr_power_level level)
{
	struct evt e = {.type = (level >= REMAPPR_POWER_SLEEP) ? EVT_SLEEP : EVT_WAKE};

	if (k_msgq_put(&evt_q, &e, K_NO_WAIT) != 0) {
		LOG_WRN("Event queue full, power level %d not applied", level);
	}
}

REMAPPR_POWER_LISTENER_DEFINE(radio_power, power_changed);
#endif

/* ---- public API ------------------------------------------------------------------------ */

int remappr_radio_init(void)
{
	struct remappr_link_bond bond;
	struct bond_load_ctx ctx = { .bond = &bond };
	struct remappr_link_chanmem chmem = {0};
	int err;

	err = settings_subsys_init();
	if (err) {
		LOG_ERR("Settings init failed (%d)", err);
		return err;
	}
	err = settings_load_subtree_direct(BOND_TREE, bond_load_cb, &ctx);
	if (err) {
		LOG_ERR("Bond load failed (%d)", err);
		remappr_crypto_zeroize(&bond, sizeof(bond));
		return err;
	}
	(void)settings_load_subtree_direct("remappr/dev", chmem_load_cb, &chmem);

	struct remappr_link_config cfg = {
		.device_type = NODE_DEVICE_TYPE,
		/* §5 role seed reported to the dongle in the v3 PAIR_REQ: a fresh node
		 * is its own STANDALONE_MAIN (+ USB_OUTPUT), matching role_mgr's
		 * REMAPPR_ROLE_NODE seed — so the dongle sees this node as the master
		 * until a node-bus election (P7) says otherwise. */
		.node_role = (uint8_t)(REMAPPR_ROLE_STANDALONE_MAIN |
				       REMAPPR_ROLE_USB_OUTPUT),
		.proto_min = REMAPPR_RADIO_PROTO_VERSION,
		.proto_max = REMAPPR_RADIO_PROTO_VERSION,
		/* LOCAL backend = 2 Mbps-class radio: 250 µs ticks (§15 4 kHz tick
		 * cap), 8 ms beacon period. kbd_every=4 → a keyboard slot every
		 * 1 ms = 1000 Hz report rate, matching the dongle's Full-Speed USB
		 * 1 kHz polling ceiling (the radio, not USB, was the prior 500 Hz
		 * limit at kbd_every=8). nRF52840 USB is Full-Speed, so 1 kHz is the
		 * host-visible max; >1 kHz needs a High-Speed-USB MCU. */
		.tdma = {
			.tick_us = CONFIG_REMAPPR_RADIO_TDMA_TICK_US,
			.ticks = CONFIG_REMAPPR_RADIO_TDMA_TICKS,
			.kbd_every = CONFIG_REMAPPR_RADIO_TDMA_KBD_EVERY,
			.kbd_phase = CONFIG_REMAPPR_RADIO_TDMA_KBD_PHASE,
		},
		.chan_seed = CHAN_SEED,
		.chan_seed_count = CHAN_SEED_COUNT,
#if defined(CONFIG_REMAPPR_RADIO_LINK_INPUT_FIRST)
		/* A peer image's device link only reaches the other half: node-bus
		 * chunks must not hold its input (docs/universal-device-model.md §8.4). */
		.input_first = true,
#endif
	};

	/* Stable identity for re-pair pipe reuse (§5.9 device_id_tail): the last 6
	 * bytes of this radio MCU's SoC id — this MCU owns the bond (§14). devid is
	 * zero-padded, so a short/failed read just yields a weaker (possibly all-0 =
	 * "unknown") id; pairing still works, the dongle just can't reuse the pipe. */
	uint8_t devid[8] = {0};
	ssize_t got = hwinfo_get_device_id(devid, sizeof(devid));

	if (got < (ssize_t)sizeof(devid)) {
		LOG_WRN("Short device ID (%d) — re-pair reuse id may be weak", (int)got);
	}
	memcpy(cfg.device_id, &devid[sizeof(devid) - REMAPPR_PAIR_DEVICE_ID_LEN],
	       REMAPPR_PAIR_DEVICE_ID_LEN);

	memset(&link, 0, sizeof(link));
	err = remappr_link_init(&link, &cfg, ctx.found ? &bond : NULL);
	/* The core holds its own copy now; only bond.link is still needed here. */
	remappr_crypto_zeroize(bond.ltk, sizeof(bond.ltk));
	if (err != REMAPPR_RP_OK) {
		LOG_ERR("Link core init failed (%d)", err);
		return -EIO;
	}
	if (ctx.found && chmem.map_count > 0U) {
		remappr_link_set_chanmem(&link, &chmem);
	}
	/* Seed the cross-thread snapshot from the persisted bond (0 if unpaired)
	 * before the service thread starts. */
	atomic_set(&self_short_id, remappr_link_self_short_id(&link));

	/* Settings a config applied before init take effect from the start,
	 * including whether an unbonded node arms pairing (auto-pair). */
	atomic_set(&settings_dirty, 0);
	settings_apply();

	err = remappr_phy_dev.init(backend_rx);
	if (err) {
		return err;
	}
	if (ctx.found) {
		err = remappr_phy_dev.set_bond(&bond.link);
		if (err) {
			return err;
		}
	}

	k_thread_create(&link_thread, link_stack,
			K_THREAD_STACK_SIZEOF(link_stack), link_thread_fn,
			NULL, NULL, NULL, K_PRIO_COOP(4), 0, K_NO_WAIT);
	k_thread_name_set(&link_thread, "remappr_radio");

	LOG_INF("Radio link up (%s)", ctx.found ? "bonded" : "unpaired");
	return 0;
}

#if defined(CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE)
int remappr_radio_suspend(bool suspend)
{
	struct evt e = {.type = suspend ? EVT_SUSPEND : EVT_RESUME};

	k_sem_reset(&suspend_done);
	if (k_msgq_put(&evt_q, &e, K_MSEC(50)) != 0) {
		return -ETIMEDOUT;
	}
	return k_sem_take(&suspend_done, K_MSEC(200)) == 0 ? 0 : -ETIMEDOUT;
}
#endif

bool remappr_radio_ready(void)
{
	return atomic_get(&link_ready) != 0;
}

uint16_t remappr_radio_self_short_id(void)
{
	/* Snapshot, not a live `link` read: the service thread owns the bond. */
	return (uint16_t)atomic_get(&self_short_id);
}

int remappr_radio_error_counters(uint32_t *mic_fail, uint16_t *tx_chan_fail,
				 uint16_t *resync)
{
	/* Racy-but-benign reads of service-thread-owned free-running counters:
	 * each is a single aligned load, and a diagnostic snapshot one tick stale
	 * is fine (no cross-field invariant to preserve). */
	if (mic_fail != NULL) {
		/* The lifetime count — session.mic_fail_count is only the §17
		 * limiter's current 10 s window and resets with every session. */
		*mic_fail = link.stat_mic_fail;
	}
	if (tx_chan_fail != NULL) {
		*tx_chan_fail = link.stat_tx_chan_fail;
	}
	if (resync != NULL) {
		*resync = link.stat_resync;
	}
	return 0;
}

int remappr_radio_relay_stats(uint16_t out[REMAPPR_RELAY_STAT_COUNT])
{
	if (out == NULL) {
		return -EINVAL;
	}
	/* Racy-but-benign, as above: each counter is one aligned load. */
	memcpy(out, link.stat_relay, sizeof(link.stat_relay));
	out[REMAPPR_RELAY_RX_EVT_FULL] = (uint16_t)atomic_get(&stat_rx_evt_full);
	out[REMAPPR_RELAY_RX_Q_FULL] = (uint16_t)atomic_get(&stat_rx_q_full);
	out[REMAPPR_RELAY_TX_Q_FULL] = (uint16_t)atomic_get(&stat_tx_q_full);
	return 0;
}

static int queue_evt(const struct evt *e)
{
#if defined(CONFIG_REMAPPR_RADIO_PEER_AGE)
	/* §8.4: an input's capture age counts from here, its hand-over. */
	struct evt stamped = *e;

	if (stamped.at_us == 0U) {
		stamped.at_us = now_us();
	}
	e = &stamped;
#endif
	return (k_msgq_put(&evt_q, e, K_NO_WAIT) == 0) ? 0 : -ENOMEM;
}

int remappr_radio_pair(bool arm)
{
	struct evt e = { .type = EVT_PAIR, .u.arm = arm };

	return queue_evt(&e);
}

int remappr_radio_unpair(void)
{
	struct evt e = { .type = EVT_UNPAIR };

	return queue_evt(&e);
}

int remappr_radio_set_role(uint8_t role)
{
	struct evt e = { .type = EVT_SET_ROLE, .u.system = role };

	return queue_evt(&e);
}

int remappr_radio_apply_settings(const struct remappr_radio_settings *s)
{
	struct remappr_radio_settings n;
	struct evt e = { .type = EVT_SETTINGS };

	if (!remappr_radio_settings_normalize(s, &n)) {
		return -EINVAL;
	}
	k_spinlock_key_t key = k_spin_lock(&settings_lock);

	settings = n;
	k_spin_unlock(&settings_lock, key);
	atomic_set(&settings_dirty, 1);
	/* Only a wake-up: if the queue is full the loop is busy and applies the
	 * dirty settings on its next pass anyway. */
	(void)queue_evt(&e);
	return 0;
}

void remappr_radio_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd_state, usage, pressed);
}

void remappr_radio_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&kbd_state, modifiers);
}

int remappr_radio_submit(void)
{
	uint8_t full[REMAPPR_KBD_NKRO_LEN];
	struct evt e = { .type = EVT_KBD };

	(void)remappr_kbd_build_nkro(&kbd_state, full);
	/* The frozen KBD_STATE report carries usages 0..0x77; the rest go as
	 * KBD_EXT, queued only when it changes. */
	memcpy(e.u.nkro, full, sizeof(e.u.nkro));

	int err = queue_evt(&e);

	if (err) {
		return err;
	}
	err = remappr_radio_submit_kbd_ext(&full[REMAPPR_RADIO_KBD_PAYLOAD]);
	if (err) {
		return err;
	}
	/* State is queued either way — the core pushes the latest state when
	 * the link comes up. -EAGAIN only says "no host right now". */
	return remappr_radio_ready() ? 0 : -EAGAIN;
}

int remappr_radio_submit_kbd_ext(const uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD])
{
	static uint8_t last[REMAPPR_RADIO_KBD_EXT_PAYLOAD];
	struct evt e = { .type = EVT_KBD_EXT };

	/* Callers submit on every keyboard report; only a change is news (the
	 * core re-sends an unACKed state on its own). One caller thread. */
	if (memcmp(last, ext, sizeof(last)) == 0) {
		return 0;
	}
	memcpy(e.u.kbd_ext, ext, sizeof(e.u.kbd_ext));

	int err = queue_evt(&e);

	if (err == 0) {
		memcpy(last, ext, sizeof(last));
	}
	return err;
}

int remappr_radio_submit_nkro(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	struct evt e = { .type = EVT_KBD };

	memcpy(e.u.nkro, nkro, sizeof(e.u.nkro));

	int err = queue_evt(&e);

	if (err) {
		return err;
	}
	return remappr_radio_ready() ? 0 : -EAGAIN;
}

int remappr_radio_input_mouse(const struct remappr_radio_mouse *m)
{
	struct evt e = { .type = EVT_MOUSE, .u.mouse = *m };

	return queue_evt(&e);
}

#if defined(CONFIG_REMAPPR_RADIO_DEVICE_JOYSTICK)
int remappr_radio_input_gamepad(const uint8_t *report)
{
	if (report == NULL) {
		return -EINVAL;
	}

	struct evt e = { .type = EVT_GAMEPAD };

	memcpy(e.u.gamepad, report, sizeof(e.u.gamepad));
	return queue_evt(&e);
}
#else
/* Only a joystick image sends gamepad state (input-layout plan §7); a keyboard
 * or mouse links none of that path. */
int remappr_radio_input_gamepad(const uint8_t *report)
{
	ARG_UNUSED(report);
	return -ENOTSUP;
}
#endif

int remappr_radio_input_consumer(uint16_t usage)
{
	struct evt e = { .type = EVT_CONSUMER, .u.consumer = usage };

	return queue_evt(&e);
}

int remappr_radio_input_system(uint8_t usage)
{
	struct evt e = { .type = EVT_SYSTEM, .u.system = usage };

	return queue_evt(&e);
}

int remappr_radio_poll_ctrl(uint8_t *buf, size_t cap)
{
	struct ctrl_frame f;

	if (buf == NULL || k_msgq_get(&ctrl_rx_q, &f, K_NO_WAIT) != 0) {
		return 0;
	}
	if (f.len > cap) {
		return -ENOMEM;
	}
	memcpy(buf, f.data, f.len);
	return f.len;
}

void remappr_radio_set_ctrl_rx_cb(remappr_radio_ctrl_rx_cb cb)
{
	atomic_ptr_set(&ctrl_rx_cb, (void *)cb);
}

int remappr_radio_send_ctrl_reply(const uint8_t *frame, size_t len)
{
	struct evt e = { .type = EVT_CTRL_TX, .len = (uint8_t)len };

	if (frame == NULL || len == 0U || len > sizeof(e.u.data)) {
		return -EINVAL;
	}
	memcpy(e.u.data, frame, len);

	int err = queue_evt(&e);

	if (err) {
		atomic_inc(&stat_tx_q_full);
	}
	return err;
}
