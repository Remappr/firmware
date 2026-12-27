// Pattern check: no GoF pattern (-) — rejected — one service thread around the pure core, the same shape as the existing device link glue
/*
 * Remappr radio_link service on an ESB peer image (docs/plans/universal-device-model.md
 * §8.4, D6 part 8c): the remappr_radio_* calls over the follower core of the
 * ACK-payload link (lib/peer_link), in place of radio_link.c and lib/radio_link.
 *
 * One thread owns the core. Input, pairing and control replies reach it through
 * a queue; between events it sleeps until the core's next wakeup. Each frame
 * goes out with the PHY's transmit-only tx(), which returns once the hub's ACK
 * came (its payload already handed to on_ack()) or the retransmits ran out.
 *
 * The core runs on the node-bus clock (remappr_node_bus_ts_now()), so a POLL's
 * send time and the time samples are already in the clock the time-sync
 * exchange uses; a sample goes out through remappr_radio_beacon_time(), the
 * call node_bus_esb.c reads.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/app_loop.h>
#include <remappr/crypto_core.h>
#include <remappr/hid_report.h>
#include <remappr/node_bus.h>
#include <remappr/node_election.h>
#include <remappr/peer_bond.h>
#include <remappr/peer_link.h>
#include <remappr/radio.h>
#include <remappr/radio_phy.h>

#include <string.h>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(remappr_radio_peer, CONFIG_REMAPPR_RADIO_LINK_SVC_LOG_LEVEL);

#define BOND_KEY REMAPPR_PEER_BOND_KEY

#define RADIO_CFG_NODE DT_NODELABEL(remappr_radio)
#if DT_NODE_HAS_PROP(RADIO_CFG_NODE, channel_seed)
static const uint8_t chan_seed[] = DT_PROP(RADIO_CFG_NODE, channel_seed);
#define CHAN_SEED       chan_seed
#define CHAN_SEED_COUNT ARRAY_SIZE(chan_seed)
#else
#define CHAN_SEED       NULL
#define CHAN_SEED_COUNT 0U
#endif

#if defined(CONFIG_REMAPPR_RADIO_DEVICE_MOUSE)
#define NODE_DEVICE_TYPE REMAPPR_RADIO_DEV_MOUSE
#else
#define NODE_DEVICE_TYPE REMAPPR_RADIO_DEV_KEYBOARD
#endif

enum evt_type {
	EVT_KBD = 0,
	EVT_KBD_EXT,
	EVT_MOUSE,
	EVT_CONSUMER,
	EVT_SYSTEM,
	EVT_PAIR,
	EVT_UNPAIR,
	EVT_CTRL_TX,
	EVT_SETTINGS, /* wake only: the loop applies settings_dirty */
	EVT_SUSPEND,  /* the hub role takes the radio */
	EVT_RESUME,   /* the device role has it back */
};

struct evt {
	uint8_t type;
	uint8_t len;
	uint32_t at_us; /* hand-over time: the capture age counts from here */
	union {
		uint8_t data[REMAPPR_RADIO_CTRL_MAX];
		uint8_t state[REMAPPR_RADIO_KBD_PAYLOAD];
		struct remappr_radio_mouse mouse;
		bool arm;
	} u;
};

K_MSGQ_DEFINE(evt_q, sizeof(struct evt), 16, 4);

struct ctrl_frame {
	uint8_t len;
	uint8_t data[REMAPPR_RADIO_CTRL_MAX];
};

K_MSGQ_DEFINE(ctrl_rx_q, sizeof(struct ctrl_frame), 4, 4);

/* A requested unpair waits for the control reply that answers it. */
#define UNPAIR_MIN_US  20000U
#define UNPAIR_MAX_US  500000U
#define UNPAIR_POLL_US 5000U
static bool unpair_wanted;
static uint32_t unpair_asked_us;

static struct remappr_plink link; /* service-thread-owned */
static atomic_t link_ready;
static atomic_t self_short_id;
static atomic_ptr_t ctrl_rx_cb;
static atomic_t stat_rx_q_full;
static atomic_t stat_tx_q_full;

static struct k_spinlock settings_lock;
static struct remappr_radio_settings settings;
static atomic_t settings_dirty;
static bool pair_user_set;

static bool suspended;
static K_SEM_DEFINE(suspend_done, 0, 1);

static struct remappr_kbd_state kbd_state; /* the caller's thread */

/* The ACK payload of the frame in flight: written by the PHY (radio IRQ) before
 * tx() returns, read by this thread after it. */
static uint8_t ack_buf[REMAPPR_PLINK_CONTAINER_MAX];
static volatile uint8_t ack_len;

/* The last time sample (§8.4): the hub's clock and ours at that instant. */
static struct k_spinlock time_lock;
static uint32_t time_hub;
static uint32_t time_local;
static bool time_seen;

static uint32_t now_us(void)
{
	return remappr_node_bus_ts_now();
}

static void on_ack(const uint8_t *data, uint8_t len)
{
	if (len > sizeof(ack_buf)) {
		return;
	}
	memcpy(ack_buf, data, len);
	ack_len = len;
}

/* ---- bond --------------------------------------------------------------------- */

struct bond_load_ctx {
	struct remappr_link_bond *bond;
	bool found;
};

static int bond_load_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
			void *param)
{
	struct bond_load_ctx *ctx = param;
	uint8_t blob[REMAPPR_PEER_BOND_LEN];
	struct remappr_peer_bond pb;

	if (key == NULL || strcmp(key, "bond") != 0 || len != sizeof(blob)) {
		return 0;
	}
	if (read_cb(cb_arg, blob, len) == (ssize_t)len && remappr_peer_bond_decode(blob, len, &pb)) {
		remappr_peer_bond_to_link(&pb, NODE_DEVICE_TYPE, ctx->bond);
		ctx->found = true;
	}
	remappr_crypto_zeroize(&pb, sizeof(pb));
	remappr_crypto_zeroize(blob, sizeof(blob));
	return 0;
}

static bool bond_load(struct remappr_link_bond *bond)
{
	struct bond_load_ctx ctx = {.bond = bond};

	(void)settings_load_subtree_direct(REMAPPR_PEER_BOND_TREE, bond_load_cb, &ctx);
	return ctx.found;
}

static int bond_store(const struct remappr_link_bond *b)
{
	struct remappr_peer_bond pb;
	uint8_t blob[REMAPPR_PEER_BOND_LEN];

	remappr_peer_bond_from_link(b, link.cfg.device_id, &pb);
	remappr_peer_bond_encode(&pb, blob);

	int err = settings_save_one(BOND_KEY, blob, sizeof(blob));

	remappr_crypto_zeroize(&pb, sizeof(pb));
	remappr_crypto_zeroize(blob, sizeof(blob));
	return err;
}

/* ---- settings ------------------------------------------------------------------ */

static bool auto_pair_wanted(void)
{
	k_spinlock_key_t key = k_spin_lock(&settings_lock);
	struct remappr_radio_settings s = settings;

	k_spin_unlock(&settings_lock, key);
	if ((s.set & REMAPPR_RADIO_SET_AUTO_PAIR) != 0U) {
		return s.auto_pair;
	}
	return IS_ENABLED(CONFIG_REMAPPR_RADIO_AUTOPAIR);
}

/* Match pairing to auto-pair while unbonded, unless an explicit request stands.
 * The peer link's timings are fixed (§8.4): only auto-pair applies. */
static void auto_pair_sync(void)
{
	bool arm = auto_pair_wanted();

	if (link.bonded || pair_user_set || link.want_pair == arm) {
		return;
	}
	(void)remappr_plink_pair_start(&link, arm);
	LOG_INF("Auto-pair %s", arm ? "armed" : "disarmed");
}

/* ---- core actions ---------------------------------------------------------------- */

static void forget_bond(void)
{
	int err = settings_delete(BOND_KEY);

	if (err) {
		LOG_WRN("Bond delete failed (%d)", err);
	}
	atomic_set(&self_short_id, 0);
	atomic_set(&link_ready, 0);
}

static void deliver_ctrl(const struct remappr_plink_out *out)
{
	remappr_radio_ctrl_rx_cb cb = (remappr_radio_ctrl_rx_cb)atomic_ptr_get(&ctrl_rx_cb);
	struct ctrl_frame f = {.len = out->ctrl_len};

	if (cb != NULL) {
		cb(out->ctrl, out->ctrl_len);
		return;
	}
	memcpy(f.data, out->ctrl, out->ctrl_len);
	if (k_msgq_put(&ctrl_rx_q, &f, K_NO_WAIT) != 0) {
		atomic_inc(&stat_rx_q_full);
		LOG_WRN("Control RX queue full, frame dropped");
	}
	remappr_app_loop_wake();
}

static void execute(int acts, const struct remappr_plink_out *out);

/* Send the frame, then hand the verdict and the ACK payload to the core. */
static void transmit(const struct remappr_plink_out *out)
{
	static struct remappr_plink_out done_out;

	ack_len = 0U;

	int rc = remappr_phy_dev.tx(out->tx_pipe, out->tx_channel, out->tx, out->tx_len);
	const struct remappr_plink_txres res = {
		.rc = rc,
		.ack = ack_buf,
		.ack_len = ack_len,
		.now_us = now_us(),
	};

	if (rc < 0 && rc != -EIO) {
		LOG_WRN("TX failed (%d)", rc);
	}
	execute(remappr_plink_tx_done(&link, &res, &done_out), &done_out);
}

static void execute(int acts, const struct remappr_plink_out *out)
{
	if (acts <= 0) {
		return;
	}
	if ((acts & REMAPPR_PLINK_ACT_BOND_STORE) != 0) {
		if (bond_store(&out->bond) != 0) {
			LOG_ERR("Bond store failed");
		}
		if (remappr_phy_dev.set_bond(&out->bond.link) != 0) {
			LOG_ERR("Bond address program failed");
		}
		atomic_set(&self_short_id, out->bond.short_id);
		LOG_INF("Paired (pipe %u)", out->bond.link.pipe);
	}
	if ((acts & REMAPPR_PLINK_ACT_BOND_CLEAR) != 0) {
		forget_bond();
		pair_user_set = false;
		auto_pair_sync();
		LOG_INF("Bond revoked: armed for a fresh pair");
	}
	if ((acts & REMAPPR_PLINK_ACT_STATE) != 0) {
		enum remappr_plink_state s = remappr_plink_state_get(&link);

		atomic_set(&link_ready, s == REMAPPR_PLINK_LINKED ? 1 : 0);
		LOG_INF("Peer link state: %d", s);
	}
	if ((acts & REMAPPR_PLINK_ACT_CTRL_RX) != 0) {
		deliver_ctrl(out);
	}
	if ((acts & REMAPPR_PLINK_ACT_TIME) != 0) {
		K_SPINLOCK(&time_lock) {
			time_hub = out->time_hub_us;
			time_local = out->time_local_us;
			time_seen = true;
		}
	}
	if ((acts & REMAPPR_PLINK_ACT_TX) != 0) {
		transmit(out);
	}
}

int remappr_radio_beacon_time(uint32_t *epoch_us, uint32_t *at_us)
{
	int rc = -ENODATA;

	K_SPINLOCK(&time_lock) {
		if (time_seen) {
			*epoch_us = time_hub;
			*at_us = time_local;
			rc = 0;
		}
	}
	return rc;
}

/* ---- service thread ------------------------------------------------------------------ */

static int init_core(void)
{
	struct remappr_link_bond bond;
	bool found = bond_load(&bond);
	struct remappr_plink_config cfg = {
		.device_type = NODE_DEVICE_TYPE,
		.node_role = (uint8_t)(REMAPPR_ROLE_STANDALONE_MAIN | REMAPPR_ROLE_USB_OUTPUT),
		.proto_min = REMAPPR_RADIO_PROTO_VERSION,
		.proto_max = REMAPPR_RADIO_PROTO_VERSION,
		.chan_seed = CHAN_SEED,
		.chan_seed_count = CHAN_SEED_COUNT,
	};
	uint8_t devid[8] = {0};

	(void)hwinfo_get_device_id(devid, sizeof(devid));
	memcpy(cfg.device_id, &devid[sizeof(devid) - REMAPPR_PAIR_DEVICE_ID_LEN],
	       REMAPPR_PAIR_DEVICE_ID_LEN);
	remappr_plink_reset(&link);

	int err = remappr_plink_init(&link, &cfg, found ? &bond : NULL);

	if (err == REMAPPR_RP_OK && found) {
		err = remappr_phy_dev.set_bond(&bond.link);
	}
	remappr_crypto_zeroize(&bond, sizeof(bond));
	atomic_set(&self_short_id, link.bonded ? link.bond.short_id : 0U);
	atomic_set(&link_ready, 0);
	auto_pair_sync();
	return err;
}

/* @return true when @p e was a suspend/resume or came while suspended. */
static bool suspend_event(const struct evt *e)
{
	if (e->type == EVT_SUSPEND) {
		suspended = true;
		atomic_set(&link_ready, 0);
		if (remappr_phy_dev.sleep != NULL) {
			(void)remappr_phy_dev.sleep();
		}
		k_sem_give(&suspend_done);
		return true;
	}
	if (e->type == EVT_RESUME) {
		/* The hub role may have paired meanwhile: start over from the bond
		 * as stored now. */
		if (remappr_phy_dev.ptx_init(on_ack) != 0 || init_core() != 0) {
			LOG_ERR("Device role restart failed");
		}
		suspended = false;
		k_sem_give(&suspend_done);
		return true;
	}
	return suspended;
}

static void handle_event(const struct evt *e)
{
	if (suspend_event(e)) {
		return;
	}
	switch (e->type) {
	case EVT_KBD:
		(void)remappr_plink_input_state(&link, REMAPPR_RADIO_REPORT_KBD_STATE, e->u.state,
						e->at_us);
		return;
	case EVT_KBD_EXT:
		(void)remappr_plink_input_state(&link, REMAPPR_RADIO_REPORT_KBD_EXT, e->u.state,
						e->at_us);
		return;
	case EVT_CONSUMER:
		(void)remappr_plink_input_state(&link, REMAPPR_RADIO_REPORT_CONSUMER, e->u.state,
						e->at_us);
		return;
	case EVT_SYSTEM:
		(void)remappr_plink_input_state(&link, REMAPPR_RADIO_REPORT_SYSTEM, e->u.state,
						e->at_us);
		return;
	case EVT_MOUSE:
		(void)remappr_plink_input_mouse(&link, &e->u.mouse, e->at_us);
		return;
	case EVT_PAIR:
		pair_user_set = true;
		(void)remappr_plink_pair_start(&link, e->u.arm);
		return;
	case EVT_UNPAIR:
		unpair_wanted = true;
		unpair_asked_us = now_us();
		return;
	case EVT_CTRL_TX:
		if (remappr_plink_send_ctrl(&link, e->u.data, e->len) != REMAPPR_RP_OK) {
			atomic_inc(&stat_tx_q_full);
			LOG_WRN("Control frame dropped: queue full");
		}
		return;
	default:
		return;
	}
}

/* Forget the other half and re-arm, once the control reply staged after the
 * request is out or UNPAIR_MAX_US have passed (never before UNPAIR_MIN_US). */
static void unpair_service(uint32_t now)
{
	const uint32_t waited = now - unpair_asked_us;
	const bool reply_out = link.ctrl.count == 0U && link.pend_kind != REMAPPR_PLINK_K_CTRL;

	if (!unpair_wanted || waited < UNPAIR_MIN_US || (!reply_out && waited < UNPAIR_MAX_US)) {
		return;
	}
	unpair_wanted = false;
	remappr_plink_unpair(&link);
	pair_user_set = true;
	forget_bond();
	LOG_INF("Unpaired: armed for a fresh pair");
}

static void link_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		uint32_t delta = suspended ? UINT32_MAX : remappr_plink_next_wakeup(&link, now_us());
		struct remappr_plink_out out;
		struct evt e;

		if (unpair_wanted && delta > UNPAIR_POLL_US) {
			delta = UNPAIR_POLL_US;
		}
		k_timeout_t timeout = (delta == 0U) ? K_NO_WAIT
				      : (delta == UINT32_MAX) ? K_FOREVER
							      : K_USEC(delta);

		if (k_msgq_get(&evt_q, &e, timeout) == 0) {
			handle_event(&e);
		}
		if (atomic_cas(&settings_dirty, 1, 0)) {
			auto_pair_sync();
		}
		if (suspended) {
			continue;
		}

		int acts = remappr_plink_service(&link, now_us(), &out);

		if (acts < 0) {
			LOG_WRN("service error (%d)", acts);
			continue;
		}
		execute(acts, &out);
		unpair_service(now_us());
	}
}

K_THREAD_STACK_DEFINE(link_stack, CONFIG_REMAPPR_RADIO_LINK_SVC_STACK_SIZE);
static struct k_thread link_thread;

/* ---- public API ------------------------------------------------------------------------ */

int remappr_radio_init(void)
{
	int err = settings_subsys_init();

	if (err) {
		LOG_ERR("Settings init failed (%d)", err);
		return err;
	}
	err = remappr_phy_dev.ptx_init(on_ack);
	if (err) {
		return err;
	}
	atomic_set(&settings_dirty, 0);
	err = init_core();
	if (err) {
		LOG_ERR("Peer link core init failed (%d)", err);
		return -EIO;
	}
	k_thread_create(&link_thread, link_stack, K_THREAD_STACK_SIZEOF(link_stack),
			link_thread_fn, NULL, NULL, NULL, K_PRIO_COOP(4), 0, K_NO_WAIT);
	k_thread_name_set(&link_thread, "remappr_radio");
	LOG_INF("Peer link up (%s)", link.bonded ? "bonded" : "unpaired");
	return 0;
}

int remappr_radio_suspend(bool suspend)
{
	struct evt e = {.type = suspend ? EVT_SUSPEND : EVT_RESUME};

	k_sem_reset(&suspend_done);
	if (k_msgq_put(&evt_q, &e, K_MSEC(50)) != 0) {
		return -ETIMEDOUT;
	}
	return k_sem_take(&suspend_done, K_MSEC(200)) == 0 ? 0 : -ETIMEDOUT;
}

bool remappr_radio_ready(void)
{
	return atomic_get(&link_ready) != 0;
}

uint16_t remappr_radio_self_short_id(void)
{
	return (uint16_t)atomic_get(&self_short_id);
}

int remappr_radio_error_counters(uint32_t *mic_fail, uint16_t *tx_chan_fail, uint16_t *resync)
{
	/* Racy-but-benign reads of free-running service-thread counters. */
	if (mic_fail != NULL) {
		*mic_fail = link.stat_mic_fail;
	}
	if (tx_chan_fail != NULL) {
		*tx_chan_fail = link.stat_tx_fail;
	}
	if (resync != NULL) {
		*resync = link.stat_sweeps;
	}
	return 0;
}

int remappr_radio_relay_stats(uint16_t out[REMAPPR_RELAY_STAT_COUNT])
{
	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(uint16_t) * REMAPPR_RELAY_STAT_COUNT);
	out[REMAPPR_RELAY_RX_Q_FULL] = (uint16_t)atomic_get(&stat_rx_q_full);
	out[REMAPPR_RELAY_TX_Q_FULL] = (uint16_t)atomic_get(&stat_tx_q_full);
	return 0;
}

static int queue_evt(struct evt *e)
{
	e->at_us = now_us();
	return (k_msgq_put(&evt_q, e, K_NO_WAIT) == 0) ? 0 : -ENOMEM;
}

int remappr_radio_pair(bool arm)
{
	struct evt e = {.type = EVT_PAIR, .u.arm = arm};

	return queue_evt(&e);
}

int remappr_radio_unpair(void)
{
	struct evt e = {.type = EVT_UNPAIR};

	return queue_evt(&e);
}

int remappr_radio_set_role(uint8_t role)
{
	ARG_UNUSED(role);
	return 0; /* the node bus carries roles on a peer link (§8.4) */
}

int remappr_radio_apply_settings(const struct remappr_radio_settings *s)
{
	struct remappr_radio_settings n;
	struct evt e = {.type = EVT_SETTINGS};

	if (!remappr_radio_settings_normalize(s, &n)) {
		return -EINVAL;
	}
	K_SPINLOCK(&settings_lock) {
		settings = n;
	}
	atomic_set(&settings_dirty, 1);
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

static int queue_state(uint8_t type, const uint8_t *state, size_t len)
{
	struct evt e = {.type = type};

	memcpy(e.u.state, state, len);

	int err = queue_evt(&e);

	if (err) {
		return err;
	}
	return remappr_radio_ready() ? 0 : -EAGAIN;
}

int remappr_radio_submit(void)
{
	uint8_t full[REMAPPR_KBD_NKRO_LEN];

	(void)remappr_kbd_build_nkro(&kbd_state, full);

	int err = queue_state(EVT_KBD, full, REMAPPR_RADIO_KBD_PAYLOAD);

	if (err && err != -EAGAIN) {
		return err;
	}
	int ext = remappr_radio_submit_kbd_ext(&full[REMAPPR_RADIO_KBD_PAYLOAD]);

	return (ext != 0) ? ext : err;
}

int remappr_radio_submit_kbd_ext(const uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD])
{
	static uint8_t last[REMAPPR_RADIO_KBD_EXT_PAYLOAD];

	/* Submitted with every keyboard report; only a change is news. */
	if (memcmp(last, ext, sizeof(last)) == 0) {
		return 0;
	}
	int err = queue_state(EVT_KBD_EXT, ext, REMAPPR_RADIO_KBD_EXT_PAYLOAD);

	if (err == 0 || err == -EAGAIN) {
		memcpy(last, ext, sizeof(last));
		return 0;
	}
	return err;
}

int remappr_radio_submit_nkro(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	return queue_state(EVT_KBD, nkro, REMAPPR_RADIO_KBD_PAYLOAD);
}

int remappr_radio_input_mouse(const struct remappr_radio_mouse *m)
{
	struct evt e = {.type = EVT_MOUSE, .u.mouse = *m};

	return queue_evt(&e);
}

int remappr_radio_input_gamepad(const uint8_t *report)
{
	ARG_UNUSED(report);
	return -ENOTSUP; /* no gamepad on the peer link (§8.4) */
}

int remappr_radio_input_consumer(uint16_t usage)
{
	const uint8_t st[REMAPPR_RADIO_CONSUMER_PAYLOAD] = {(uint8_t)usage, (uint8_t)(usage >> 8)};
	struct evt e = {.type = EVT_CONSUMER};

	memcpy(e.u.state, st, sizeof(st));
	return queue_evt(&e);
}

int remappr_radio_input_system(uint8_t usage)
{
	struct evt e = {.type = EVT_SYSTEM};

	e.u.state[0] = usage;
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
	struct evt e = {.type = EVT_CTRL_TX, .len = (uint8_t)len};

	if (frame == NULL || len == 0U || len > sizeof(e.u.data)) {
		return -EINVAL;
	}
	/* The service thread moves queued frames into the link's CTRL queue and
	 * drops what does not fit: refuse here, so the caller can wait. */
	if (link.ctrl.count + k_msgq_num_used_get(&evt_q) >= CONFIG_REMAPPR_PEER_LINK_CTRL_DEPTH) {
		return -EAGAIN;
	}
	memcpy(e.u.data, frame, len);

	int err = queue_evt(&e);

	if (err) {
		atomic_inc(&stat_tx_q_full);
	}
	return err;
}
