// Pattern check: no GoF pattern (-) — rejected — single loop thread around the hub library and its ACK queue, as before
/*
 * The coordinator's mini-hub on an ESB peer link (docs/plans/universal-device-model.md
 * §8.4, the ACK-payload link of D6 part 8). lib/dongle_hub does the protocol
 * (pairing, sessions, decrypt, merge, failsafe); lib/peer_link's hub queue
 * builds what goes back. The radio never leaves receive: everything for the
 * member rides the ACK of one of its frames, one payload armed at a time, and
 * the member's next new frame proves it arrived (the PHY's delivered callback).
 *
 * The hub listens on the start channel of the seed list (picked by its base
 * address, as the member picks it), on the first channel while its pairing
 * window is open, and moves to the next channel after DWELL_US without a frame;
 * a member that loses it sweeps the list. A POLL's echo carries its receive
 * time, stamped in the radio callback on the node-bus clock.
 *
 * The loop runs only while this half owns the radio as the hub
 * (remappr_peer_hub_start/stop); the hub is not thread-safe, so every request
 * from another thread (pairing, CTRL) and every radio event is queued to it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
#include <remappr/peer_link.h>
#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>

LOG_MODULE_REGISTER(remappr_peer_hub, LOG_LEVEL_INF);

#define PEER_HUB_STACK  CONFIG_REMAPPR_CLUSTER_ESB_PEER_HUB_STACK
#define PEER_HUB_PRIO   K_PRIO_COOP(4)
#define TICK_US         8000U    /* failsafe, roster, channel dwell */
#define DWELL_US        1000000U /* no frame this long: the next channel */

enum evt_type {
	EVT_RX = 0,
	EVT_DELIVERED,
	EVT_PAIR,
};

struct evt {
	uint8_t type;
	uint8_t pipe;
	uint8_t len;
	int8_t rssi;
	uint32_t at_us;  /* EVT_RX: heard at, node-bus clock (the echo's stamp) */
	uint32_t pair_ms;
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};

K_MSGQ_DEFINE(peer_hub_q, sizeof(struct evt), 8, 4);

/* Plaintext CTRL for the member, sealed when the ACK queue has room. Its own
 * queue, so a node-bus burst never crowds out received frames. */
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
static struct remappr_plink_hub hq;
static uint8_t member_pipe;    /* the bonded member's pipe, 0 = none */
static atomic_t linked;        /* mirror of the member's liveness */

#if DT_NODE_HAS_PROP(DT_NODELABEL(remappr_radio), channel_seed)
static const uint8_t allowed_channels[] = DT_PROP(DT_NODELABEL(remappr_radio), channel_seed);
#else
static const uint8_t allowed_channels[] = REMAPPR_RADIO_CHANNEL_SEED_DEFAULT;
#endif
/* The member sweeps at most this much of the seed (lib/peer_link). */
#define CHAN_COUNT MIN(ARRAY_SIZE(allowed_channels), REMAPPR_LINK_SEED_MAX)

static uint8_t chan_idx;       /* where the hub dwells */
static int16_t listen_ch = -1; /* where the radio listens now */
static uint32_t last_frame_us; /* node-bus clock */
static uint32_t heard_us;      /* the last frame's arrival, node-bus clock */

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

static void execute(int acts, const struct remappr_hub_out *out, const struct evt *rx)
{
	if (acts <= 0) {
		return;
	}
	if ((acts & INPUT_ACTS) != 0 && input_cb != NULL) {
		input_cb(acts, out);
	}
	if ((acts & REMAPPR_HUB_ACT_TX) != 0 &&
	    remappr_plink_hub_push(&hq, out->tx_pipe, out->tx, out->tx_len) != REMAPPR_RP_OK) {
		LOG_WRN("ACK queue full, reply dropped");
	}
	if ((acts & REMAPPR_HUB_ACT_POLL) != 0 && rx != NULL) {
		remappr_plink_hub_echo(&hq, rx->pipe, out->poll_us, rx->at_us);
	}
	if ((acts & REMAPPR_HUB_ACT_BOND_STORE) != 0) {
		bond_store(out->bond);
		if (member_pipe != 0U) {
			/* F7-Q7: the new pairing replaced the bonded member. */
			(void)remappr_node_bus_request_rekey();
		}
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

/* Radio IRQ: stamp the arrival on the node-bus clock (a POLL's echo carries it). */
static void radio_rx_cb(uint8_t pipe, const uint8_t *data, uint8_t len, int8_t rssi)
{
	struct evt e = {.type = EVT_RX, .pipe = pipe, .len = len, .rssi = rssi,
			.at_us = remappr_node_bus_ts_now()};

	if (len > sizeof(e.data)) {
		return;
	}
	memcpy(e.data, data, len);
	(void)k_msgq_put(&peer_hub_q, &e, K_NO_WAIT); /* full state: the next resyncs */
}

/* Radio IRQ, before the frame that proved it: queued ahead of that frame. */
static void ack_delivered_cb(uint8_t pipe)
{
	struct evt e = {.type = EVT_DELIVERED, .pipe = pipe};

	/* Lost to a full queue, the payload stays armed: the stale rule frees it. */
	(void)k_msgq_put(&peer_hub_q, &e, K_NO_WAIT);
}

/* Listen where the hub should be: the first channel while pairing (and its
 * DONE replay), else the dwell channel. A linked member keeps the channel it
 * is on when the pairing ends. */
static void retune(void)
{
	const bool pairing = pair_open || replay_armed;
	uint8_t want;

	if (!pairing && listen_ch == allowed_channels[0] && atomic_get(&linked) != 0) {
		chan_idx = 0U;
	}
	want = pairing ? allowed_channels[0] : allowed_channels[chan_idx];
	if (want == listen_ch) {
		return;
	}
	if (remappr_phy_hub.ack_listen(want) == 0) {
		listen_ch = want;
	}
}

static void handle(const struct evt *e)
{
	struct remappr_hub_out out;

	switch (e->type) {
	case EVT_PAIR:
		pair_set(e->pair_ms);
		return;
	case EVT_DELIVERED:
		remappr_plink_hub_delivered(&hq, e->pipe);
		return;
	default:
		break;
	}
	last_frame_us = e->at_us;
	heard_us = e->at_us;
	int acts = remappr_hub_rx(&hub, e->pipe, e->data, e->len, k_uptime_get_32(), now_us32(),
				  &out);

	remappr_plink_hub_heard(&hq, &hub, e->pipe, e->at_us);
	execute(acts, &out, e);
}

/* Seal queued member CTRL while the ACK queue has room. A chunk with no session
 * to seal under is dropped: the node bus above repeats what must arrive. */
static void ctrl_fill(void)
{
	struct ctrl_chunk c;
	struct remappr_hub_out out;

	while (hq.count < CONFIG_REMAPPR_PEER_LINK_HUB_DEPTH &&
	       k_msgq_get(&ctrl_dl_q, &c, K_NO_WAIT) == 0) {
		if (member_pipe != 0U &&
		    remappr_hub_tx_control(&hub, member_pipe, c.data, c.len, &out) ==
			    REMAPPR_HUB_ACT_TX) {
			(void)remappr_plink_hub_push(&hq, member_pipe, out.tx, out.tx_len);
		}
	}
}

/* Arm the next ACK payload, or free the slot a silent pipe holds. */
static void pump(void)
{
	struct remappr_plink_hub_out ho;

	ctrl_fill();
	for (int i = 0; i < 2; i++) {
		const uint32_t now = remappr_node_bus_ts_now();
		enum remappr_plink_hub_verdict v = remappr_plink_hub_next(&hq, now, &ho);

		if (v == REMAPPR_PLINK_HUB_ARM) {
			if (remappr_phy_hub.ack_put(ho.pipe, ho.buf, ho.len) == 0) {
				remappr_plink_hub_armed(&hq, &ho, now);
			}
			return;
		}
		if (v != REMAPPR_PLINK_HUB_DROP) {
			return;
		}
		(void)remappr_phy_hub.ack_drop();
		remappr_plink_hub_dropped(&hq);
	}
}

static void tick(uint32_t now)
{
	struct remappr_hub_out out;

	execute(remappr_hub_tick(&hub, now_us32(), &out), &out, NULL);
	pair_timeouts();
	if (!pair_open && !replay_armed && now - last_frame_us >= DWELL_US) {
		chan_idx = (uint8_t)((chan_idx + 1U) % CHAN_COUNT);
		last_frame_us = now;
	}
	atomic_set(&linked, member_pipe != 0U && hub.pipe[member_pipe].session_up &&
				    (hub.failsafe.roster & BIT(member_pipe)) != 0U);
	retune();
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
	remappr_plink_hub_init(&hq);
	chan_idx = remappr_plink_chan_start(addr_base, CHAN_COUNT);
	listen_ch = allowed_channels[chan_idx];
	last_frame_us = remappr_node_bus_ts_now();
	remappr_phy_hub.set_ack_cb(ack_delivered_cb);
	return remappr_phy_hub.init(addr_base, addr_prefixes, (uint8_t)listen_ch, radio_rx_cb);
}

static void run(void)
{
	uint32_t next;
	struct evt e;

	if (hub_up() != 0) {
		return;
	}
	LOG_INF("Mini-hub up on channel %d", listen_ch);
	next = remappr_node_bus_ts_now() + TICK_US;
	while (atomic_get(&want_run) != 0) {
		const uint32_t now = remappr_node_bus_ts_now();
		const int32_t wait_us = (int32_t)(next - now);

		if (wait_us <= 0) {
			tick(now);
			next = now + TICK_US;
		} else if (k_msgq_get(&peer_hub_q, &e, K_USEC(wait_us)) == 0) {
			handle(&e);
		}
		pump();
	}
	remappr_phy_hub.set_ack_cb(NULL);
	(void)remappr_phy_hub.ack_drop();
	pair_open = false;
	replay_armed = false;
	listen_ch = -1;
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
	if (frame == NULL || len == 0U || len >= sizeof(c.data)) {
		return -EINVAL;
	}
	memcpy(c.data, frame, len);
	return k_msgq_put(&ctrl_dl_q, &c, K_NO_WAIT) == 0 ? 0 : -EAGAIN;
}

bool remappr_peer_hub_linked(void)
{
	return atomic_get(&linked) != 0;
}

bool remappr_peer_hub_heard_within(uint32_t us)
{
	/* Signed: the hub thread can stamp a frame after we read the clock. */
	return atomic_get(&linked) != 0 &&
	       (int32_t)(remappr_node_bus_ts_now() - heard_us) < (int32_t)us;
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
	/* The loop sees the flag within one tick (8 ms). */
	return k_sem_take(&stopped_sem, K_MSEC(100)) == 0 ? 0 : -ETIMEDOUT;
}

int remappr_peer_hub_pair(uint32_t ms)
{
	struct evt e = {.type = EVT_PAIR, .pair_ms = ms};

	return k_msgq_put(&peer_hub_q, &e, K_NO_WAIT) == 0 ? 0 : -EAGAIN;
}
