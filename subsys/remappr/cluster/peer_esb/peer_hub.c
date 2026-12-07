// Pattern check: no GoF pattern (-) — rejected — single loop thread around the hub library, modelled on the dongle loop
/*
 * The coordinator's mini-hub on an ESB peer link (docs/universal-device-model.md
 * §8.4). lib/dongle_hub does the protocol (pairing, sessions, decrypt, merge,
 * failsafe, beacon); this is its loop, like the dongle's (app/remappr/src/
 * dongle/dongle.c) without USB, relay or LEDs: decoded input and CTRL go to the
 * callbacks the peer glue sets.
 *
 * One member, so the TX window opens every 8 ms period, not once per 32 ms
 * dwell: the beacon plus whatever downlink is queued. Each window flips the
 * radio PTX and back (a full ESB re-init); the member knows the schedule.
 *
 * The loop runs only while this half owns the radio as the hub
 * (remappr_peer_hub_start/stop); the hub is not thread-safe, so every request
 * from another thread (pairing) is queued to it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

#include <remappr/crypto_core.h>
#include <remappr/dongle_hub.h>
#include <remappr/node_bus.h>
#include <remappr/peer_bond.h>
#include <remappr/peer_esb.h>
#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>

LOG_MODULE_REGISTER(remappr_peer_hub, LOG_LEVEL_INF);

#define PEER_HUB_STACK  CONFIG_REMAPPR_CLUSTER_ESB_PEER_HUB_STACK
#define PEER_HUB_PRIO   K_PRIO_COOP(4)
#define DL_DEPTH        4
#define DL_MAX_TRIES    5 /* windows a unicast downlink is retried across */

enum evt_type {
	EVT_RX = 0,
	EVT_PAIR,
};

struct evt {
	uint8_t type;
	uint8_t pipe;
	uint8_t len;
	int8_t rssi;
	uint32_t pair_ms;
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};

K_MSGQ_DEFINE(peer_hub_q, sizeof(struct evt), 8, 4);

/* Plaintext CTRL for the member, sealed when a window has room (dl_fill). Its
 * own queue, so a node-bus burst never crowds out received frames. */
struct ctrl_chunk {
	uint8_t len;
	uint8_t data[REMAPPR_RADIO_CTRL_MAX];
};

K_MSGQ_DEFINE(ctrl_dl_q, sizeof(struct ctrl_chunk), 12, 1);
static K_SEM_DEFINE(start_sem, 0, 1);
static K_SEM_DEFINE(stopped_sem, 0, 1);
static atomic_t want_run;
static atomic_t running;

static remappr_peer_hub_input_cb input_cb;
static remappr_peer_hub_ctrl_cb ctrl_cb;

static struct remappr_hub hub; /* loop-thread-owned; zero-initialized */
static uint8_t member_pipe;    /* the bonded member's pipe, 0 = none */
static atomic_t linked;        /* mirror of the member's liveness */

static const struct remappr_tdma_config tdma_grid = {
	.tick_us = CONFIG_REMAPPR_RADIO_TDMA_TICK_US,
	.ticks = CONFIG_REMAPPR_RADIO_TDMA_TICKS,
	.kbd_every = CONFIG_REMAPPR_RADIO_TDMA_KBD_EVERY,
	.kbd_phase = CONFIG_REMAPPR_RADIO_TDMA_KBD_PHASE,
};

#if DT_NODE_HAS_PROP(DT_NODELABEL(remappr_radio), channel_seed)
static const uint8_t allowed_channels[] = DT_PROP(DT_NODELABEL(remappr_radio), channel_seed);
#else
static const uint8_t allowed_channels[] = REMAPPR_RADIO_CHANNEL_SEED_DEFAULT;
#endif

/* ---- downlink queues (sent in the next window) -------------------------- */

struct dl_frame {
	uint8_t pipe; /* 0 = broadcast on the pairing/beacon address */
	uint8_t len;
	uint8_t tries;
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};

static struct dl_frame dl[DL_DEPTH];
static uint8_t dl_count;

static void dl_push(uint8_t pipe, const uint8_t *data, uint8_t len)
{
	if (dl_count >= DL_DEPTH || len > sizeof(dl[0].data)) {
		LOG_WRN("Downlink queue full, frame dropped");
		return;
	}
	dl[dl_count] = (struct dl_frame){.pipe = pipe, .len = len};
	memcpy(dl[dl_count].data, data, len);
	dl_count++;
}

/* Seal queued member CTRL into the free downlink slots. A chunk with no session
 * to seal under is dropped: the node bus above repeats what must arrive. */
static void dl_fill(void)
{
	struct ctrl_chunk c;
	struct remappr_hub_out out;

	while (dl_count < DL_DEPTH && k_msgq_get(&ctrl_dl_q, &c, K_NO_WAIT) == 0) {
		if (member_pipe != 0U &&
		    remappr_hub_tx_control(&hub, member_pipe, c.data, c.len, &out) ==
			    REMAPPR_HUB_ACT_TX) {
			dl_push(member_pipe, out.tx, out.tx_len);
		}
	}
}

/* Broadcasts go once; a unicast the member did not ACK is kept for a later
 * window (up to DL_MAX_TRIES), in order. */
static void dl_send(void)
{
	uint8_t kept = 0U;

	for (uint8_t i = 0U; i < dl_count; i++) {
		struct dl_frame *f = &dl[i];
		int r;

		if (f->pipe == REMAPPR_RADIO_PIPE_PAIRING) {
			(void)remappr_phy_hub.window_tx(f->data, f->len);
			continue;
		}
		r = (kept != 0U) ? -EAGAIN : remappr_phy_hub.window_tx_uni(f->pipe, f->data, f->len);
		if (r == REMAPPR_PHY_TX_ACKED) {
			continue;
		}
		if (kept != 0U || ++f->tries < DL_MAX_TRIES) {
			dl[kept++] = *f; /* kept <= i: the in-place move is safe */
		}
	}
	dl_count = kept;
}

/* ---- the one bond (settings REMAPPR_PEER_BOND_KEY, shared with the device
 * link: peer_bond.h) ----------------------------------------------------------- */

/* The pipe addresses this hub runs on: the bond's, or its own chip id's while
 * unbonded (set by hub_up; a fresh pair hands these out). */
static uint8_t addr_base[REMAPPR_PAIR_ADDR_LEN];
static uint8_t addr_prefixes[8];

static int bond_load_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
			void *param)
{
	struct remappr_peer_bond *b = param;
	uint8_t blob[REMAPPR_PEER_BOND_LEN];

	if (key == NULL || strcmp(key, "bond") != 0 || len != sizeof(blob)) {
		return 0; /* not the record, or another layout: start unbonded */
	}
	if (read_cb(cb_arg, blob, len) == (ssize_t)len) {
		(void)remappr_peer_bond_decode(blob, len, b);
	}
	remappr_crypto_zeroize(blob, sizeof(blob));
	return 0;
}

/* @return 1 with @p b filled when a bond is stored, else 0. */
static size_t bond_load(struct remappr_peer_bond *b)
{
	memset(b, 0, sizeof(*b));
	if (settings_subsys_init() != 0 ||
	    settings_load_subtree_direct(REMAPPR_PEER_BOND_TREE, bond_load_cb, b) != 0) {
		return 0U;
	}
	return (b->link.pipe != 0U) ? 1U : 0U;
}

static void bond_store(const struct remappr_hub_bond *h)
{
	struct remappr_peer_bond b;
	uint8_t blob[REMAPPR_PEER_BOND_LEN];
	int err;

	remappr_peer_bond_from_hub(h, addr_base, addr_prefixes[h->pipe & 7U],
				   REMAPPR_RADIO_PROTO_VERSION, &b);
	remappr_peer_bond_encode(&b, blob);
	err = settings_save_one(REMAPPR_PEER_BOND_KEY, blob, sizeof(blob));
	remappr_crypto_zeroize(&b, sizeof(b));
	remappr_crypto_zeroize(blob, sizeof(blob));
	if (err) {
		LOG_ERR("Peer bond store failed (%d)", err);
		return;
	}
	LOG_INF("Peer bonded on pipe %u", h->pipe);
}

/* ---- pairing window -------------------------------------------------------- */

static bool pair_open;
static int64_t pair_deadline_ms;
static bool replay_armed;
static int64_t replay_deadline_ms;

static void pair_set(uint32_t ms)
{
	int ret = remappr_hub_pair_window(&hub, ms != 0U);

	replay_armed = false;
	pair_open = (ms != 0U) && ret >= 0;
	if (ms != 0U && ret < 0) {
		LOG_WRN("Pairing window refused (%d)", ret);
		return;
	}
	pair_deadline_ms = k_uptime_get() + ms;
	LOG_INF("Peer pairing window %s", pair_open ? "open" : "closed");
}

static void pair_timeouts(void)
{
	const int64_t now = k_uptime_get();

	if (pair_open && now >= pair_deadline_ms) {
		pair_set(0U);
	}
	if (replay_armed && now >= replay_deadline_ms) {
		replay_armed = false; /* the PAIR_DONE replay grace is over */
		(void)remappr_hub_pair_window(&hub, false);
	}
}

/* The hub's clock: raw uptime µs, compared by unsigned difference (as the
 * dongle feeds it), so the ~71 min wrap is harmless. */
static uint32_t now_us32(void)
{
	return (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

/* ---- hub actions ------------------------------------------------------------ */

#define INPUT_ACTS                                                                         \
	(REMAPPR_HUB_ACT_KBD_REPORT | REMAPPR_HUB_ACT_MOUSE_REPORT |                       \
	 REMAPPR_HUB_ACT_CONSUMER | REMAPPR_HUB_ACT_SYSTEM | REMAPPR_HUB_ACT_GAMEPAD)

static void execute(int acts, const struct remappr_hub_out *out)
{
	if (acts <= 0) {
		return;
	}
	if ((acts & INPUT_ACTS) != 0 && input_cb != NULL) {
		input_cb(acts, out);
	}
	if ((acts & REMAPPR_HUB_ACT_TX) != 0) {
		dl_push(REMAPPR_RADIO_PIPE_PAIRING, out->tx, out->tx_len);
	}
	if ((acts & REMAPPR_HUB_ACT_BOND_STORE) != 0) {
		bond_store(out->bond);
		member_pipe = out->bond->pipe;
		remappr_crypto_zeroize(hub.bond_out.ltk, sizeof(hub.bond_out.ltk));
		/* The hub shut the window itself; keep the exchange for a PAIR_DONE
		 * replay to a member whose DONE was lost (as the dongle does). */
		pair_open = false;
		replay_armed = true;
		replay_deadline_ms = k_uptime_get() + CONFIG_REMAPPR_DONGLE_PAIR_DONE_REPLAY_MS;
	}
	if ((acts & REMAPPR_HUB_ACT_CTRL_RX) != 0 && ctrl_cb != NULL) {
		ctrl_cb(out->ctrl, out->ctrl_len);
	}
	if ((acts & REMAPPR_HUB_ACT_LINK_DROP) != 0) {
		LOG_WRN("Peer link dropped (MIC-failure limit)");
	}
}

/* ---- the loop ----------------------------------------------------------------- */

static void radio_rx_cb(uint8_t pipe, const uint8_t *data, uint8_t len, int8_t rssi)
{
	struct evt e = {.type = EVT_RX, .pipe = pipe, .len = len, .rssi = rssi};

	if (len > sizeof(e.data)) {
		return;
	}
	memcpy(e.data, data, len);
	(void)k_msgq_put(&peer_hub_q, &e, K_NO_WAIT); /* full state: the next resyncs */
}

static void handle(const struct evt *e)
{
	struct remappr_hub_out out;

	if (e->type == EVT_PAIR) {
		pair_set(e->pair_ms);
		return;
	}
	execute(remappr_hub_rx(&hub, e->pipe, e->data, e->len, k_uptime_get_32(),
			       now_us32(), &out),
		&out);
}

static void window(uint32_t epoch, uint32_t period_us)
{
	struct remappr_hub_out out;
	uint8_t beacon[REMAPPR_RADIO_BEACON_WIRE_MAX];
	const uint32_t period = epoch / period_us;
	const uint8_t channel = remappr_hub_channel(&hub, period / REMAPPR_RADIO_HOP_PERIODS);
	const int len = remappr_hub_beacon(&hub, epoch, beacon, sizeof(beacon));

	dl_fill();
	if (len > 0 && remappr_phy_hub.window_begin(channel) == 0) {
		(void)remappr_phy_hub.window_tx(beacon, (size_t)len);
		dl_send();
		(void)remappr_phy_hub.window_end();
	}
	execute(remappr_hub_tick(&hub, now_us32(), &out), &out);
	pair_timeouts();
	atomic_set(&linked, member_pipe != 0U && hub.pipe[member_pipe].session_up &&
				    (hub.failsafe.roster & BIT(member_pipe)) != 0U);
}

/* Pipe addresses: the bond's, so a half that paired as the member runs the hub
 * on the same address after a role swap; unbonded, from this chip's id as the
 * dongle does (make_addresses). Pipe i's prefix is (prefix & 0xF8) | i. */
static void make_addresses(const struct remappr_peer_bond *b)
{
	uint8_t devid[8] = {0};
	uint8_t high;

	if (b->link.pipe != 0U) {
		memcpy(addr_base, b->link.addr_base, sizeof(addr_base));
		high = b->link.addr_prefix & 0xF8U;
	} else {
		(void)hwinfo_get_device_id(devid, sizeof(devid));
		memcpy(addr_base, devid, sizeof(addr_base));
		high = devid[4] & 0xF8U;
	}
	addr_prefixes[0] = REMAPPR_RADIO_PAIR_ADDR_PREFIX;
	for (uint8_t i = 1U; i <= REMAPPR_RADIO_MAX_DEVICES; i++) {
		addr_prefixes[i] = (uint8_t)(high | i);
	}
}

static int hub_up(void)
{
	struct remappr_peer_bond stored;
	struct remappr_hub_bond bond;
	struct remappr_hub_config cfg = {
		.proto_min = REMAPPR_RADIO_PROTO_VERSION,
		.proto_max = REMAPPR_RADIO_PROTO_VERSION,
	};
	const size_t n = bond_load(&stored);
	int err;

	make_addresses(&stored);
	member_pipe = stored.link.pipe;
	memcpy(cfg.addr_base, addr_base, sizeof(cfg.addr_base));
	memcpy(cfg.addr_prefix, addr_prefixes, sizeof(cfg.addr_prefix));
	remappr_peer_bond_to_hub(&stored, &bond);
	remappr_crypto_zeroize(&stored, sizeof(stored));
	memset(&hub, 0, sizeof(hub));
	err = remappr_hub_init(&hub, &cfg, allowed_channels, ARRAY_SIZE(allowed_channels),
			       REMAPPR_RADIO_HOP_MIN, &bond, n);
	remappr_crypto_zeroize(&bond, sizeof(bond));
	if (err != REMAPPR_RP_OK) {
		LOG_ERR("Mini-hub init failed (%d)", err);
		return -EIO;
	}
	return remappr_phy_hub.init(addr_base, addr_prefixes, remappr_hub_channel(&hub, 0),
				    radio_rx_cb);
}

static void run(void)
{
	const uint32_t period_us = remappr_tdma_period_us(&tdma_grid);
	uint32_t next;
	struct evt e;

	if (hub_up() != 0) {
		return;
	}
	LOG_INF("Mini-hub up, period %u us", period_us);
	/* The epoch is the node-bus clock, windows on its period grid. */
	next = remappr_node_bus_ts_now();
	next += remappr_peer_hub_until_window(next, period_us);
	while (atomic_get(&want_run) != 0) {
		const uint32_t now = remappr_node_bus_ts_now();
		const int32_t wait_us = (int32_t)(next - now);

		if (wait_us <= 0) {
			window(now, period_us);
			next = now + remappr_peer_hub_until_window(now, period_us);
			continue;
		}
		if (k_msgq_get(&peer_hub_q, &e, K_USEC(wait_us)) == 0) {
			handle(&e);
		}
	}
	pair_open = false;
	replay_armed = false;
	dl_count = 0U;
	atomic_set(&linked, 0);
	remappr_hub_reset(&hub); /* zeroizes the sessions; the bond is in settings */
}

static void peer_hub_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		(void)k_sem_take(&start_sem, K_FOREVER);
		atomic_set(&running, 1);
		run();
		atomic_set(&running, 0);
		k_msgq_purge(&peer_hub_q);
		k_msgq_purge(&ctrl_dl_q);
		k_sem_give(&stopped_sem);
	}
}

K_THREAD_DEFINE(peer_hub_tid, PEER_HUB_STACK, peer_hub_thread, NULL, NULL, NULL, PEER_HUB_PRIO,
		0, 0);

/* ---- API ------------------------------------------------------------------------ */

void remappr_peer_hub_set_input_cb(remappr_peer_hub_input_cb cb)
{
	input_cb = cb;
}

void remappr_peer_hub_set_ctrl_cb(remappr_peer_hub_ctrl_cb cb)
{
	ctrl_cb = cb;
}

int remappr_peer_hub_send_ctrl(const uint8_t *frame, size_t len)
{
	struct ctrl_chunk c = {.len = (uint8_t)len};

	if (atomic_get(&running) == 0) {
		return -ENODEV;
	}
	if (frame == NULL || len == 0U || len > sizeof(c.data)) {
		return -EINVAL;
	}
	memcpy(c.data, frame, len);
	return k_msgq_put(&ctrl_dl_q, &c, K_NO_WAIT) == 0 ? 0 : -EAGAIN;
}

bool remappr_peer_hub_linked(void)
{
	return atomic_get(&linked) != 0;
}

enum remappr_peer_bond_side remappr_peer_bond_side(void)
{
	struct remappr_peer_bond b;
	uint8_t devid[8] = {0};
	bool member;

	if (bond_load(&b) == 0U) {
		return REMAPPR_PEER_BOND_NONE;
	}
	/* The device link's identity: the chip id's last 6 bytes (radio_link.c). */
	(void)hwinfo_get_device_id(devid, sizeof(devid));
	member = memcmp(b.member_id, &devid[sizeof(devid) - sizeof(b.member_id)],
			sizeof(b.member_id)) == 0;
	remappr_crypto_zeroize(&b, sizeof(b));
	return member ? REMAPPR_PEER_BOND_MEMBER : REMAPPR_PEER_BOND_HUB;
}

bool remappr_peer_bond_is_member(void)
{
	return remappr_peer_bond_side() == REMAPPR_PEER_BOND_MEMBER;
}

void remappr_peer_hub_start(void)
{
	if (atomic_set(&want_run, 1) == 0) {
		k_sem_reset(&stopped_sem);
		k_sem_give(&start_sem);
	}
}

int remappr_peer_hub_stop(void)
{
	if (atomic_set(&want_run, 0) == 0) {
		return 0; /* was not started */
	}
	/* The loop sees the flag within one period (8 ms). */
	return k_sem_take(&stopped_sem, K_MSEC(100)) == 0 ? 0 : -ETIMEDOUT;
}

int remappr_peer_hub_pair(uint32_t ms)
{
	struct evt e = {.type = EVT_PAIR, .pair_ms = ms};

	return k_msgq_put(&peer_hub_q, &e, K_NO_WAIT) == 0 ? 0 : -EAGAIN;
}
