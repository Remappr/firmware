// pattern-check: skip — code moved verbatim from app/remappr/src/node/keyboard/kb_node_bus.c (D5 part 2).
/*
 * A follower's forward path (subsys/remappr/cluster/include/remappr/cluster_fwd.h, §9.1). It has no
 * local host, so its function reports go UPSTREAM over the node bus as input
 * events (mode B: the resolved HID usage in input_id) for the coordinator to
 * merge onto its host link.
 *
 * The settled state is diffed against what actually went upstream, so only
 * changed usages (edges) go on the wire — and a cache entry is committed only
 * once the bus ACCEPTED its edge. remappr_node_bus_submit_input() refuses
 * (-EAGAIN) until the upstream link is READY, and may report a full TX queue;
 * an edge refused during a (re)join stays pending and the run loop retries it
 * every tick (remappr_cluster_fwd_retry), instead of the key being silently
 * "already forwarded" until it is pressed again. Everything here runs on the
 * run-loop thread.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <remappr/app_loop.h>
#include <remappr/cluster_fwd.h>
#include <remappr/hid.h>
#include <remappr/hid_report.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE)
#include <remappr/behavior_table.h> /* REMAPPR_MOUSE_KEY */
#include <remappr/mouse.h>          /* struct remappr_radio_mouse, buttons */
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
#include <remappr/joystick.h> /* REMAPPR_JOY_REPORT_LEN */
#endif

LOG_MODULE_DECLARE(remappr_cluster, LOG_LEVEL_INF);

static struct remappr_kbd_state fwd_last; /* what the coordinator was sent */
static struct remappr_kbd_state fwd_want; /* the latest settled report     */
static uint16_t fwd_consumer_want, fwd_consumer_sent;
static uint16_t fwd_sysctrl_want, fwd_sysctrl_sent;
static bool fwd_dirty; /* some edge above was refused: retry next tick */
static uint8_t fwd_seq;
/* §N5a: a role change (degrade/rejoin, fired on the node_bus thread) requests a
 * cache re-sync; it is consumed here on the engine thread — the sole writer of
 * the caches — so the reset never races a live forward. */
static atomic_t fwd_reset;

bool remappr_cluster_fwd_submit(uint8_t kind, uint16_t input_id, bool pressed,
				uint32_t age_us)
{
	struct remappr_input_event ev = {
		.kind = kind,
		.pressed = pressed,
		.seq = fwd_seq & 0x7,
		.input_id = input_id,
	};
	int rc = remappr_node_bus_submit_input_aged(&ev, age_us);

	if (rc != 0) {
		LOG_DBG("forward kind %u id 0x%04x %s refused (%d)", kind, input_id,
			pressed ? "down" : "up", rc);
		return false;
	}
	fwd_seq++;
	return true;
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
void remappr_cluster_fwd_mark_dirty(void)
{
	fwd_dirty = true;
}
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE)
/* D5 (§9.2): a mouse member's pointer report. Buttons diff to POINTER edges
 * (mode B, ruling 8); motion and scroll, already scaled and accelerated here
 * (ruling 3), are summed and leave as at most one MOTION and one SCROLL record
 * per pass (ruling 2), each half saturated to i8 with the rest carried into the
 * next record (ruling 1). A pass runs per report and, while anything is left,
 * per run-loop retry. */
static int32_t mfwd_dx, mfwd_dy, mfwd_v, mfwd_h;
static uint8_t mfwd_btn_want, mfwd_btn_sent;
static atomic_t mfwd_reset;

/* The carry is bounded (D5 HIL): one record drains at most 127 a half per
 * report, so motion arriving faster than that (a high-DPI flick, a stalled
 * link) would keep the cursor moving long after the hand stopped. Past four
 * records' worth the excess is dropped; a wider record is the later fix. */
#define MFWD_CARRY_MAX (4 * INT8_MAX)

/* A button change waits for the MOTION records owed when it happened, so the
 * coordinator sees a drag's motion before its release (D5 HIL). Motion that
 * arrives after the change does not hold it back, so a steady flood cannot
 * starve it. A second change while one waits rides with the first. */
static uint8_t mfwd_btn_hold;

static int32_t mfwd_carry(int32_t acc, int32_t add)
{
	return CLAMP(acc + add, -MFWD_CARRY_MAX, MFWD_CARRY_MAX);
}

/* Records one half needs to drain: 127 per record up, 128 down (i8). */
static uint8_t mfwd_half_records(int32_t v)
{
	if (v >= 0) {
		return (uint8_t)((v + 126) / 127);
	}
	return (uint8_t)((127 - v) / 128);
}

static uint8_t mfwd_motion_records(void)
{
	return MAX(mfwd_half_records(mfwd_dx), mfwd_half_records(mfwd_dy));
}

/* Taken only while coordinated: the release report the arbiter sends the
 * uplink as it leaves it must still diff against what the coordinator holds. */
static void mfwd_take_reset(void)
{
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	if (!remappr_cluster_uplink_active()) {
		return;
	}
#endif
	if (!atomic_cas(&mfwd_reset, 1, 0)) {
		return;
	}
	/* A new coordinated stretch: the coordinator holds nothing of ours (the
	 * departure released it), and motion summed before belongs to no link. */
	mfwd_dx = 0;
	mfwd_dy = 0;
	mfwd_v = 0;
	mfwd_h = 0;
	mfwd_btn_sent = 0U;
	mfwd_btn_hold = 0U;
}

/* One record of the pair; the remainder stays only once the bus took it.
 * @return true when a record went out. */
static bool mfwd_send_pair(uint8_t kind, int32_t *hi, int32_t *lo)
{
	struct remappr_input_event ev;
	int32_t h = *hi;
	int32_t l = *lo;

	if (h == 0 && l == 0) {
		return false;
	}
	(void)remappr_input_pair_pack(kind, &h, &l, &ev);
	if (!remappr_cluster_fwd_submit(kind, ev.input_id, false, 0U)) {
		return false;
	}
	*hi = h;
	*lo = l;
	return true;
}

static void mfwd_sync_buttons(void)
{
	const uint8_t diff = mfwd_btn_want ^ mfwd_btn_sent;

	for (uint8_t b = 0U; b <= REMAPPR_MOUSE_BUTTON_MAX; b++) {
		const uint8_t m = (uint8_t)BIT(b);
		const bool now = (mfwd_btn_want & m) != 0U;

		if ((diff & m) == 0U ||
		    !remappr_cluster_fwd_submit(REMAPPR_INPUT_POINTER,
						(uint16_t)((REMAPPR_MOUSE_KEY << 8) | b), now, 0U)) {
			continue; /* unchanged, or refused: the next pass retries it */
		}
		mfwd_btn_sent ^= m;
	}
}

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE)
/* A keyboard with a pointer goes on typing through a coordinator that takes no
 * pointer (ruling 6). Its pointer then does nothing, and nothing is saved up. */
static bool mfwd_shut;

static bool mfwd_taken(void)
{
	return (remappr_node_bus_upstream_caps() & REMAPPR_NODE_CAP_MOTION) != 0U;
}

/* @p buttons: held now. @return false while the coordinator takes no pointer. */
static bool mfwd_open(uint8_t buttons)
{
	if (!mfwd_taken()) {
		mfwd_shut = true;
		mfwd_dx = 0;
		mfwd_dy = 0;
		mfwd_v = 0;
		mfwd_h = 0;
		mfwd_btn_hold = 0U;
		mfwd_btn_want = buttons;
		return false;
	}
	if (mfwd_shut) {
		/* This coordinator may be a new one, or the one from before: press what
		 * is held, and release what went up meanwhile. */
		mfwd_shut = false;
		mfwd_btn_sent &= (uint8_t)~buttons;
	}
	return true;
}
#else
static inline bool mfwd_open(uint8_t buttons)
{
	ARG_UNUSED(buttons);
	return true; /* a mouse has its uplink only under a coordinator that takes it */
}
#endif

static void mfwd_sync(void)
{
	if (mfwd_send_pair(REMAPPR_INPUT_MOTION, &mfwd_dx, &mfwd_dy) && mfwd_btn_hold > 0U) {
		mfwd_btn_hold--;
	}
	/* Motion that cancelled out leaves nothing to wait for. */
	mfwd_btn_hold = MIN(mfwd_btn_hold, mfwd_motion_records());
	if (mfwd_btn_hold == 0U) {
		mfwd_sync_buttons();
	}
	(void)mfwd_send_pair(REMAPPR_INPUT_SCROLL, &mfwd_v, &mfwd_h);
}

static bool mfwd_owed(void)
{
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE)
	if (mfwd_shut) {
		return mfwd_taken();
	}
#endif
	return mfwd_btn_want != mfwd_btn_sent || mfwd_dx != 0 || mfwd_dy != 0 ||
	       mfwd_v != 0 || mfwd_h != 0 || atomic_get(&mfwd_reset) != 0;
}

void remappr_cluster_fwd_mouse(const struct remappr_radio_mouse *report)
{
	mfwd_take_reset();
	if (!mfwd_open(report->buttons)) {
		return;
	}
	if (report->buttons != mfwd_btn_want && mfwd_btn_want == mfwd_btn_sent) {
		mfwd_btn_hold = mfwd_motion_records(); /* owed before this report */
	}
	mfwd_dx = mfwd_carry(mfwd_dx, report->dx);
	mfwd_dy = mfwd_carry(mfwd_dy, report->dy);
	mfwd_v = mfwd_carry(mfwd_v, report->wheel);
	mfwd_h = mfwd_carry(mfwd_h, report->hwheel);
	mfwd_btn_want = report->buttons;
	mfwd_sync();
}
#define FWD_MOUSE_OWED() mfwd_owed()
#else
#define FWD_MOUSE_OWED() false
#endif /* CONFIG_REMAPPR_CLUSTER_FWD_MOUSE */

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
/* §9.2: the whole state of this node's gamepad. The bus sends it, and repeats it
 * while something is held, but forgets it when the parent goes or stops taking it. So
 * the bus is handed the newest state again in every pass: it sends only what its
 * parent does not have.
 *
 * Nothing from before a time alone is left here, so no reset clears it: as the arbiter
 * leaves the uplink it hands over the gamepad at rest (host_link_release_gamepad()),
 * before any other link gets a report. It would put that off for a link that stalled,
 * which the uplink never does: it refuses no report (cluster_uplink.c).
 *
 * Under a coordinator without a gamepad (only a keyboard types through one, ruling 6)
 * nothing goes out until that changes. */
static uint8_t gfwd_want[REMAPPR_JOY_REPORT_LEN] = {[4] = REMAPPR_JOY_HAT_CENTRED};
static bool gfwd_owed; /* taken, but the join is not through yet */

static void gfwd_sync(void)
{
	gfwd_owed = remappr_node_bus_fn_report_taken(REMAPPR_FN_REPORT_GAMEPAD) &&
		    remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, gfwd_want,
					       sizeof(gfwd_want)) == -EAGAIN;
}

void remappr_cluster_fwd_gamepad(const uint8_t *report)
{
	memcpy(gfwd_want, report, sizeof(gfwd_want));
	gfwd_sync();
}
#define FWD_GAMEPAD_OWED() gfwd_owed
#else
#define FWD_GAMEPAD_OWED() false
#endif /* CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD */

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_KBD)
#define FWD_KBD_OWED() (fwd_dirty || atomic_get(&fwd_reset) != 0)
#else
#define FWD_KBD_OWED() false
#endif

/* Push every difference between what the coordinator was sent and what this
 * node currently holds; commit each one only once the bus accepts it. */
static void fwd_sync(void)
{
	bool ok = true;

	if (atomic_cas(&fwd_reset, 1, 0)) {
		/* Drop the stale caches so every currently-held key re-emits as a
		 * fresh press upstream after a rejoin (no key silently stuck "already
		 * forwarded" against the old coordinator). */
		fwd_last = (struct remappr_kbd_state){0};
		fwd_consumer_sent = 0U;
		fwd_sysctrl_sent = 0U;
		fwd_seq = 0;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* Refused mode-A edges are stale too: never replay them later. */
		remappr_cluster_fwd_raw_clear();
#endif
	}

	fwd_dirty = false;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: this follower forwards RAW positions from the run loop (the
	 * coordinator resolves the whole-cluster keymap), so its locally-resolved
	 * report is NOT forwarded — the local engine ran only to stay ready for a
	 * standalone (parent-loss) fallback to its own keymap. Out of mode A, a
	 * refused raw edge is moot: the resolved path below carries the state. */
	if (remappr_node_bus_position_mode_active()) {
		if (!remappr_cluster_fwd_raw_retry()) {
			fwd_dirty = true; /* still not accepted: retry next tick */
		}
		return;
	}
	remappr_cluster_fwd_raw_clear();
#endif

	for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
		uint8_t m = (uint8_t)(1U << (usage & 0x7));
		bool now = (fwd_want.bitmap[usage >> 3] & m) != 0;
		bool was = (fwd_last.bitmap[usage >> 3] & m) != 0;

		if (now == was) {
			continue;
		}
		if (!remappr_cluster_fwd_submit(REMAPPR_INPUT_KEY, usage, now, 0U)) {
			ok = false;
			continue;
		}
		fwd_last.bitmap[usage >> 3] ^= m;
		LOG_DBG("forward HID usage 0x%02x %s upstream", usage,
			now ? "down" : "up");
	}

	/* Modifiers (0xE0..0xE7) live in a separate byte, above the bitmap range,
	 * so the key loop above never sees them. Diff the modifier byte bit-for-bit
	 * and forward each changed bit as an ordinary INPUT_KEY usage (0xE0+bit);
	 * the master folds it back onto its modifier byte with
	 * remappr_kbd_set_modifier_key. Same wire kind, same edge-diff discipline as
	 * the key bitmap — an old master simply drops these usages (as today). */
	uint8_t mod_changed = fwd_want.modifiers ^ fwd_last.modifiers;

	for (uint8_t bit = 0U; bit < 8U; bit++) {
		uint8_t m = (uint8_t)(1U << bit);

		if ((mod_changed & m) == 0U) {
			continue;
		}

		bool now = (fwd_want.modifiers & m) != 0U;
		uint8_t usage = (uint8_t)(REMAPPR_KBD_MODIFIER_USAGE_MIN + bit);

		if (!remappr_cluster_fwd_submit(REMAPPR_INPUT_KEY, usage, now, 0U)) {
			ok = false;
			continue;
		}
		fwd_last.modifiers ^= m;
		LOG_DBG("forward modifier usage 0x%02x %s upstream", usage,
			now ? "down" : "up");
	}

	/* Consumer / system-control are full-state (usage while held, 0 on release):
	 * send the current value whenever it differs from what went out. */
	if (fwd_consumer_want != fwd_consumer_sent) {
		if (remappr_cluster_fwd_submit(REMAPPR_INPUT_CONSUMER, fwd_consumer_want,
					       fwd_consumer_want != 0U, 0U)) {
			fwd_consumer_sent = fwd_consumer_want;
		} else {
			ok = false;
		}
	}
	if (fwd_sysctrl_want != fwd_sysctrl_sent) {
		if (remappr_cluster_fwd_submit(REMAPPR_INPUT_SYSCTRL, fwd_sysctrl_want,
					       fwd_sysctrl_want != 0U, 0U)) {
			fwd_sysctrl_sent = fwd_sysctrl_want;
		} else {
			ok = false;
		}
	}

	fwd_dirty = !ok;
}

void remappr_cluster_fwd_retry(void)
{
	/* Only a follower forwards: on the coordinator submit_input() delivers to
	 * its own sink, which would merge this (stale) follower-era state into the
	 * host report as if a remote node had sent it. */
	if (remappr_node_bus_is_main()) {
		return;
	}
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	if (!remappr_cluster_uplink_active()) {
		return; /* alone: nothing goes upstream (§5.4) */
	}
#endif
	if (FWD_KBD_OWED()) {
		fwd_sync();
	}
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE)
	mfwd_take_reset();
	if (mfwd_open(mfwd_btn_want)) {
		mfwd_sync();
	}
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
	gfwd_sync();
#endif
}

bool remappr_cluster_fwd_pending(void)
{
	/* Alone (§5.4), nothing goes upstream, so nothing is pending. */
	return !remappr_node_bus_is_main() &&
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	       remappr_cluster_uplink_active() &&
#endif
	       (FWD_KBD_OWED() || FWD_MOUSE_OWED() || FWD_GAMEPAD_OWED());
}

void remappr_cluster_fwd_pointer(uint8_t op, uint8_t code, bool pressed)
{
	/* (logical_id << 8) | local_index, the documented input_id shape: the
	 * pointer op is the logical id, its button/direction the index. An edge
	 * the bus refuses is not retried (edges carry no state to resync from);
	 * a departed or rejoining follower's held pointer is released by the
	 * coordinator's synthesized releases. */
	(void)remappr_cluster_fwd_submit(REMAPPR_INPUT_POINTER,
					 (uint16_t)(((uint16_t)op << 8) | code), pressed, 0U);
	LOG_DBG("forward pointer op %u code %u %s upstream", op, code,
		pressed ? "down" : "up");
}

void remappr_cluster_fwd_reset(void)
{
	/* Now, not with the caches: the bus may advertise them before the run loop comes. */
	remappr_node_bus_forget_held();
	atomic_set(&fwd_reset, 1);
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE)
	atomic_set(&mfwd_reset, 1);
#endif
	remappr_app_loop_wake(); /* the run loop re-syncs the forward caches */
}

void remappr_cluster_fwd_kbd(const struct remappr_kbd_state *state)
{
	fwd_want = *state;
	fwd_sync();
}

/* The follower's engine resolved a Consumer-page media key (e.g. Volume-Up).
 * It has no local host, so forward the full-state usage upstream as an
 * INPUT_CONSUMER event; the master routes it out the active host link. The
 * consumer callback fires once per edge (usage on press, 0 on release); the
 * value is resynced from fwd_sync, so a refused release is retried. */
void remappr_cluster_fwd_consumer(uint16_t usage)
{
	fwd_consumer_want = usage;
	fwd_sync();
}

/* Same as the consumer path for a GD System Control usage (power/sleep/wake).
 * The follower has no host link of its own, so without this a &syscontrol key on
 * a follower module does nothing at all. */
void remappr_cluster_fwd_sysctrl(uint16_t usage)
{
	fwd_sysctrl_want = usage;
	fwd_sync();
}

/* While this node drives its own link, keep the forward value current: a later
 * demotion re-emits it upstream, and a release sent locally must not leave a stale
 * press behind. With the cluster uplink, the arbiter's uplink sink owns this value. */
void remappr_cluster_fwd_track_consumer(uint16_t usage)
{
	if (!IS_ENABLED(CONFIG_REMAPPR_CLUSTER_UPLINK)) {
		fwd_consumer_want = usage;
	}
}

void remappr_cluster_fwd_track_sysctrl(uint16_t usage)
{
	if (!IS_ENABLED(CONFIG_REMAPPR_CLUSTER_UPLINK)) {
		fwd_sysctrl_want = usage;
	}
}
