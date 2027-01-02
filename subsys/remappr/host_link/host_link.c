/*
 * Remappr host-link arbiter — the Strategy Context over the remappr_hid_sink
 * transports (universal node system plan §4.2).
 *
 * Registers a small set of transport sinks and, on each settled report, drives
 * the single highest-priority ready one. On a change of active sink it releases
 * every key on the outgoing sink first, so a USB<->dongle<->BLE switch cannot
 * strand a held key. This replaces the three hand-copied per-transport fan-out
 * loops that used to live in the keyboard_node app.
 *
 * Pure of any transport dependency (only the settled-state struct + logging), so
 * it builds and is contract-tested on native_sim with mock sinks; the concrete
 * USB/BLE/radio adapters live in host_link_sinks.c.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/host_link.h>
#include <remappr/hid_report.h>
#include <remappr/radio_proto.h> /* struct remappr_radio_mouse (pointer report) */

LOG_MODULE_REGISTER(remappr_host_link, CONFIG_REMAPPR_HOST_LINK_LOG_LEVEL);

/* USB + 2.4 GHz + BLE today, with headroom for a future transport. */
#define HOST_LINK_MAX_SINKS 4

/* One owner at a time. The keyboard report comes from the engine thread, but a
 * coordinator also forwards followers' media/system usages from the node-bus
 * thread and key-driven pointer motion from elsewhere; every entry point below
 * runs under this lock so the active link, the held aux usages, the stall and
 * replay state and the sinks' own buffers never see two threads. Recursive, so
 * a sink callback that re-enters is fine. Never taken from an ISR. */
static K_MUTEX_DEFINE(host_link_lock);

static const struct remappr_hid_sink *sinks[HOST_LINK_MAX_SINKS];
static uint8_t sink_count;

/* The sink last selected by remappr_host_link_submit(); the keyboard report
 * path owns switching, exactly as the old engine_report `active` static did. */
static const struct remappr_hid_sink *active_sink;

/* Held media / system-control key state, so a switch can release it on the link
 * the host is no longer reading (the keyboard bitmap is replayed on the new link
 * by submit(); consumer/sysctrl are momentary and are not replayed). aux_link is
 * the sink the most recent non-zero aux usage was routed to. */
static const struct remappr_hid_sink *aux_link;
static uint16_t held_consumer;
static uint16_t held_sysctrl;

static void (*link_observer)(const struct remappr_hid_sink *active);

/* §5.4 isolated switch: the last keyboard state handed to the arbiter, and the
 * keys still held from before a switch to or from an isolated sink, kept out
 * of the new link until each is released. */
static struct remappr_kbd_state held_last;
static struct remappr_kbd_state suppressed;

/* Drop from `suppressed` every key @p state no longer holds, and return @p state
 * without the ones still suppressed. */
static struct remappr_kbd_state host_link_unsuppressed(const struct remappr_kbd_state *state)
{
	struct remappr_kbd_state out = *state;

	suppressed.modifiers &= state->modifiers;
	out.modifiers &= (uint8_t)~suppressed.modifiers;
	for (size_t i = 0; i < sizeof(out.bitmap); i++) {
		suppressed.bitmap[i] &= state->bitmap[i];
		out.bitmap[i] &= (uint8_t)~suppressed.bitmap[i];
	}
	return out;
}

/* Internal "no sink took it" result of host_link_drive(): positive so it can
 * never collide with a sink's -errno. The public submit maps it to 0. */
#define HOST_LINK_DROPPED 1

/* Report kinds a link switch releases on the outgoing sink — and, under link
 * health, the ones a cooling sink still owes its host (sink_owed[]). */
#define HOST_LINK_REL_KBD      BIT(0)
#define HOST_LINK_REL_MOUSE    BIT(1)
#define HOST_LINK_REL_CONSUMER BIT(2)
#define HOST_LINK_REL_SYSCTRL  BIT(3)
#define HOST_LINK_REL_GAMEPAD  BIT(4)

static const struct remappr_kbd_state kbd_released;     /* every key up */
static const struct remappr_radio_mouse mouse_released; /* no button, no motion */
/* No buttons, hat centred, every axis at 0. */
static const uint8_t gamepad_released[REMAPPR_RADIO_GAMEPAD_PAYLOAD] =
	REMAPPR_RADIO_GAMEPAD_NEUTRAL;

#if CONFIG_REMAPPR_HOST_LINK_REPLAY_MS > 0
/* Ceiling for the doubling replay backoff: a link that keeps refusing is
 * re-tried (and logs) about once a second, not every run-loop tick. */
#define HOST_LINK_REPLAY_MAX_MS 1000U

/* Stale-host replay. A keyboard report no sink took (none ready, every ready
 * one failed, or the submit errored) used to be dropped for good, so a dropped
 * RELEASE left the key held on the host — auto-repeating — until the next key
 * event. replay_host is the last state a host accepted; replay_stale says the
 * latest settled state differs from it and still has to be re-driven
 * (remappr_host_link_replay_due). A refused state equal to replay_host is not
 * stale: the host already shows it, so a dead host with nothing held costs no
 * retries at all. */
static struct remappr_kbd_state replay_host;
static bool replay_stale;
static uint32_t replay_due_ms;
static uint32_t replay_backoff_ms;

static bool host_link_state_equal(const struct remappr_kbd_state *a,
				  const struct remappr_kbd_state *b)
{
	return a->modifiers == b->modifiers &&
	       memcmp(a->bitmap, b->bitmap, sizeof(a->bitmap)) == 0;
}

/* Record the outcome of driving @p state: @p err 0 = a host accepted it. */
static void host_link_track(const struct remappr_kbd_state *state, int err)
{
	if (err == 0) {
		replay_host = *state;
		replay_stale = false;
		replay_backoff_ms = 0U;
		return;
	}
	if (host_link_state_equal(state, &replay_host)) {
		replay_stale = false; /* the host already shows exactly this */
		return;
	}
	replay_backoff_ms = (replay_backoff_ms == 0U)
				    ? CONFIG_REMAPPR_HOST_LINK_REPLAY_MS
				    : MIN(replay_backoff_ms * 2U, HOST_LINK_REPLAY_MAX_MS);
	replay_due_ms = k_uptime_get_32() + replay_backoff_ms;
	replay_stale = true;
}
#else
static inline void host_link_track(const struct remappr_kbd_state *state, int err)
{
	ARG_UNUSED(state);
	ARG_UNUSED(err);
}
#endif /* CONFIG_REMAPPR_HOST_LINK_REPLAY_MS > 0 */

#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
/* §N5a link-health: a sink's ready() means "enumerated & not suspended", NOT
 * "the host is draining". When submit() reports it could not deliver (the
 * non-blocking HID path returns -EAGAIN once its in-flight credits stall), cool
 * that sink down so host_link_pick() skips it and the report falls through to
 * the next transport; re-probe once the window elapses. Parallel to sinks[]:
 * 0 = healthy, else a k_uptime_get_32() deadline (a stored 0 would read as
 * healthy, so a wrapped-to-0 deadline is bumped to 1). */
static uint32_t sink_stall_until[HOST_LINK_MAX_SINKS];

/* Releases a cooling sink skipped when the arbiter fell away from it
 * (HOST_LINK_REL_* bits, parallel to sinks[]). Its host still shows what it last
 * took — a held key auto-repeating there — and a link that is no longer picked
 * is never driven again, so the debt is paid by host_link_flush_owed() once the
 * cooldown elapses. Only a sink the keyboard path stalled can owe, so it always
 * carries the keyboard triplet. */
static uint8_t sink_owed[HOST_LINK_MAX_SINKS];

/* Consecutive -ENOMEM refusals per sink (parallel to sinks[]). A BLE notify
 * that finds the controller's TX buffers full for one connection event is
 * busy, not dead: cooling it down for REMAPPR_HOST_LINK_STALL_MS blanked typing
 * for a second when BLE was the only link. Only a run of
 * REMAPPR_HOST_LINK_BUSY_TRIES refusals counts as a stall. */
static uint8_t sink_busy[HOST_LINK_MAX_SINKS];

static bool host_link_stalled(uint8_t i, uint32_t now)
{
	return sink_stall_until[i] != 0U &&
	       (int32_t)(sink_stall_until[i] - now) > 0;
}

static void host_link_mark_stalled(const struct remappr_hid_sink *link, uint32_t now)
{
	uint32_t until = now + CONFIG_REMAPPR_HOST_LINK_STALL_MS;

	if (until == 0U) {
		until = 1U;
	}
	for (uint8_t i = 0; i < sink_count; i++) {
		if (sinks[i] == link) {
			sink_stall_until[i] = until;
			return;
		}
	}
}

static void host_link_clear_stall(const struct remappr_hid_sink *link)
{
	for (uint8_t i = 0; i < sink_count; i++) {
		if (sinks[i] == link) {
			sink_stall_until[i] = 0U;
			sink_busy[i] = 0U;
			return;
		}
	}
}

/* @p link refused with -ENOMEM: true while that is still a short busy spell
 * (retry the same link later), false once it has gone on long enough to be a
 * stall. */
static bool host_link_note_busy(const struct remappr_hid_sink *link)
{
	for (uint8_t i = 0; i < sink_count; i++) {
		if (sinks[i] != link) {
			continue;
		}
		if (sink_busy[i] + 1U >= CONFIG_REMAPPR_HOST_LINK_BUSY_TRIES) {
			sink_busy[i] = 0U;
			return false;
		}
		sink_busy[i]++;
		return true;
	}
	return false;
}

/* While @p link is cooling down after failing to deliver, record the release
 * kinds in @p kinds as owed to its host and return true; else return false. */
static bool host_link_owe_if_stalled(const struct remappr_hid_sink *link, uint8_t kinds)
{
	uint32_t now = k_uptime_get_32();

	for (uint8_t i = 0; i < sink_count; i++) {
		if (sinks[i] != link) {
			continue;
		}
		if (!host_link_stalled(i, now)) {
			return false;
		}
		sink_owed[i] |= kinds;
		return true;
	}
	return false;
}

/* True when some sink owes its host a release and can be tried again: cooled
 * down and ready. Cheap while nothing is owed (no sink op is called). */
static bool host_link_owed_due(void)
{
	uint32_t now = k_uptime_get_32();

	for (uint8_t i = 0; i < sink_count; i++) {
		if (sink_owed[i] != 0U && !host_link_stalled(i, now) && sinks[i]->ready()) {
			return true;
		}
	}
	return false;
}

/* A delivery failure from a link pick() thought was ready: the non-blocking HID
 * submit could not hand the report to a draining host. -EAGAIN is the credit
 * stall signal; -ENOMEM is a transient buffer exhaustion (a BLE notify with the
 * controller's TX buffers full), which only stalls after a run of them
 * (host_link_note_busy). */
static inline bool host_link_delivery_failed(int err)
{
	return err == -EAGAIN || err == -ENOMEM;
}
#endif /* CONFIG_REMAPPR_HOST_LINK_HEALTH */

int remappr_host_link_register(const struct remappr_hid_sink *sink)
{
	bool has_kbd, any_kbd;

	if (sink == NULL || sink->ready == NULL) {
		return -EINVAL;
	}
	/* A sink must carry at least one output kind. The keyboard report needs the
	 * full set_key/set_modifiers/submit triplet (a partial triplet is malformed);
	 * a pointer or joystick node registers a sink with that triplet NULL and
	 * mouse or gamepad set. */
	has_kbd = sink->set_key != NULL && sink->set_modifiers != NULL &&
		  sink->submit != NULL;
	any_kbd = sink->set_key != NULL || sink->set_modifiers != NULL ||
		  sink->submit != NULL;
	if ((any_kbd && !has_kbd) ||
	    (!has_kbd && sink->mouse == NULL && sink->gamepad == NULL)) {
		return -EINVAL;
	}
	for (uint8_t i = 0; i < sink_count; i++) {
		if (sinks[i] == sink) {
			return 0; /* idempotent */
		}
	}
	if (sink_count >= HOST_LINK_MAX_SINKS) {
		return -ENOMEM;
	}
	sinks[sink_count++] = sink;
	return 0;
}

/* Highest-priority sink whose transport is ready right now, or NULL. Ties keep
 * the first registered — registration order is stable, priorities are distinct
 * (enum remappr_transport_class), so ties do not occur in practice. */
static const struct remappr_hid_sink *host_link_pick(void)
{
	const struct remappr_hid_sink *best = NULL;
#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
	uint32_t now = k_uptime_get_32();
#endif

	for (uint8_t i = 0; i < sink_count; i++) {
		const struct remappr_hid_sink *s = sinks[i];

#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
		if (s->ready() && !host_link_stalled(i, now) &&
		    (best == NULL || s->priority > best->priority)) {
			best = s;
		}
#else
		if (s->ready() && (best == NULL || s->priority > best->priority)) {
			best = s;
		}
#endif
	}
	return best;
}

/* Load @p state into @p link's pending keyboard report: one copy through the
 * optional set_state op, else set_modifiers + a set_key per usage (the
 * per-report hot path — about 120 indirect calls without set_state). */
static void host_link_load(const struct remappr_hid_sink *link,
			   const struct remappr_kbd_state *state)
{
	if (link->set_state != NULL) {
		struct remappr_kbd_state s = *state;

		/* Usage 0 is "no event": the set_key loop below never carries it, so
		 * the fast path must not either (a merged remote bitmap could). */
		s.bitmap[0] &= (uint8_t)~BIT(0);
		link->set_state(&s);
		return;
	}
	link->set_modifiers(state->modifiers);
	for (uint8_t usage = 1; usage <= REMAPPR_KBD_USAGE_MAX; usage++) {
		link->set_key(usage, (state->bitmap[usage >> 3] &
				      (1U << (usage & 0x7))) != 0);
	}
}

/* True when a release on @p s should clear its pending state but defer the
 * submit: under link health, a sink cooling down for not delivering would only
 * fail the release too — after another full submit timeout on this thread, or,
 * for a blocking pointer submit, never. The release kinds in @p kinds are owed
 * instead and paid once the cooldown elapses (host_link_flush_owed). */
static bool host_link_defer_release(const struct remappr_hid_sink *s, uint8_t kinds)
{
#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
	return host_link_owe_if_stalled(s, kinds);
#else
	ARG_UNUSED(s);
	ARG_UNUSED(kinds);
	return false;
#endif
}

/* Send the media / system-control releases in @p kinds on @p s. */
static void host_link_send_aux_release(const struct remappr_hid_sink *s, uint8_t kinds)
{
	if ((kinds & HOST_LINK_REL_CONSUMER) != 0U) {
		(void)s->consumer(0);
	}
	if ((kinds & HOST_LINK_REL_SYSCTRL) != 0U) {
		(void)s->sysctrl(0);
	}
}

/* Release every key on the sink we are leaving so a switch cannot strand a held
 * key there (a transport that keeps its last state across a drop and replays it
 * at link-up is scrubbed too). */
static void host_link_release(const struct remappr_hid_sink *s)
{
	if (s == NULL || s->set_key == NULL || s->submit == NULL) {
		return; /* nothing, or a pointer-only sink with no keyboard state */
	}
	host_link_load(s, &kbd_released);
	if (!host_link_defer_release(s, HOST_LINK_REL_KBD)) {
		(void)s->submit();
	}
}

/* Release a held media / system-control key on the link we are leaving so it
 * cannot stick on a transport the host is no longer reading. @p keep is the
 * link we are switching to — nothing is released if the held aux key already
 * lives there. */
static void host_link_release_aux(const struct remappr_hid_sink *keep)
{
	uint8_t kinds = 0U;

	if (aux_link == NULL || aux_link == keep) {
		return;
	}
	if (held_consumer != 0U && aux_link->consumer != NULL) {
		kinds |= HOST_LINK_REL_CONSUMER;
	}
	if (held_sysctrl != 0U && aux_link->sysctrl != NULL) {
		kinds |= HOST_LINK_REL_SYSCTRL;
	}
	if (kinds != 0U && !host_link_defer_release(aux_link, kinds)) {
		host_link_send_aux_release(aux_link, kinds);
	}
	held_consumer = 0U;
	held_sysctrl = 0U;
	aux_link = NULL;
}

/* Zero the pointer report on the link we are leaving so a held mouse button
 * cannot stick on a transport the host is no longer reading. No-op on a
 * keyboard-only sink (mouse == NULL). */
static void host_link_release_mouse(const struct remappr_hid_sink *s)
{
	if (s == NULL || s->mouse == NULL || host_link_defer_release(s, HOST_LINK_REL_MOUSE)) {
		return;
	}
	(void)s->mouse(&mouse_released);
}

/* Put the gamepad back to neutral on the link we are leaving so a deflected
 * stick or held button cannot stick there. No-op on a sink without one. */
static void host_link_release_gamepad(const struct remappr_hid_sink *s)
{
	if (s == NULL || s->gamepad == NULL ||
	    host_link_defer_release(s, HOST_LINK_REL_GAMEPAD)) {
		return;
	}
	(void)s->gamepad(gamepad_released);
}

/* A media / system-control / pointer RELEASE a ready link failed to take (a
 * full radio queue, a USB credit timeout). Only the keyboard bitmap is replayed
 * by state, so without this a lost release left Volume-Up or a mouse button held
 * on the host until the next press of that kind. Retried on every entry until
 * the link takes it, the link goes away, or a newer report of that kind
 * replaces it. */
static const struct remappr_hid_sink *aux_retry_link;
static uint8_t aux_retry_kinds;

static void host_link_note_failed_release(const struct remappr_hid_sink *link, uint8_t kind,
					  int err)
{
	/* Owe only what a retry can fix. -ENODEV / -ENOTSUP (no such interface on
	 * this board) never clear, and owing them would keep the replay due and
	 * re-send the keyboard report every tick forever. */
	const bool transient = err == -EAGAIN || err == -EBUSY || err == -ENOMEM;

	if (!transient) {
		aux_retry_kinds &= (uint8_t)~kind;
		return;
	}
	if (aux_retry_link != link) {
		aux_retry_kinds = 0U; /* releases owed to a link we left are moot */
	}
	aux_retry_link = link;
	aux_retry_kinds |= kind;
}

static bool host_link_aux_retry_due(void)
{
	return aux_retry_kinds != 0U && aux_retry_link != NULL && aux_retry_link->ready();
}

static void host_link_retry_aux(void)
{
	if (!host_link_aux_retry_due()) {
		return;
	}
	const struct remappr_hid_sink *s = aux_retry_link;

	if ((aux_retry_kinds & HOST_LINK_REL_CONSUMER) != 0U && s->consumer != NULL) {
		host_link_note_failed_release(s, HOST_LINK_REL_CONSUMER, s->consumer(0));
	}
	if ((aux_retry_kinds & HOST_LINK_REL_SYSCTRL) != 0U && s->sysctrl != NULL) {
		host_link_note_failed_release(s, HOST_LINK_REL_SYSCTRL, s->sysctrl(0));
	}
	if ((aux_retry_kinds & HOST_LINK_REL_MOUSE) != 0U && s->mouse != NULL) {
		host_link_note_failed_release(s, HOST_LINK_REL_MOUSE, s->mouse(&mouse_released));
	}
}

#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
/* Pay the releases each cooled-down, ready sink still owes its host. The
 * keyboard release doubles as the re-probe: a failure re-arms the cooldown and
 * keeps the debt; only a delivered one (proof the host drains again) clears the
 * stall and lets the pointer / media releases follow — a blocking pointer
 * submit into a host that is not draining would never return. Runs before the
 * drive, so a recovered higher-priority link is won back on the same submit. */
static void host_link_flush_owed(void)
{
	uint32_t now = k_uptime_get_32();

	for (uint8_t i = 0; i < sink_count; i++) {
		const struct remappr_hid_sink *s = sinks[i];
		uint8_t owed = sink_owed[i];

		if (owed == 0U || host_link_stalled(i, now) || !s->ready()) {
			continue;
		}
		host_link_load(s, &kbd_released);
		if (s->submit() != 0) {
			host_link_mark_stalled(s, now);
			continue;
		}
		sink_stall_until[i] = 0U;
		sink_owed[i] = 0U;
		LOG_INF("Host link %s: owed release delivered", s->name);
		if ((owed & HOST_LINK_REL_MOUSE) != 0U) {
			(void)s->mouse(&mouse_released);
		}
		if ((owed & HOST_LINK_REL_GAMEPAD) != 0U) {
			(void)s->gamepad(gamepad_released);
		}
		host_link_send_aux_release(s, owed);
	}
}
#else
static inline void host_link_flush_owed(void)
{
}
#endif /* CONFIG_REMAPPR_HOST_LINK_HEALTH */

/* Switch the active link, releasing every report kind on the outgoing sink
 * first — keyboard keys, a held pointer button, a deflected gamepad and a held
 * media/system key — so no state is stranded on a transport the host is no
 * longer reading. Shared by the keyboard, pointer and gamepad submit paths,
 * which all own active_sink. Each release is a no-op on a sink that lacks that
 * report kind. */
static void host_link_switch_to(const struct remappr_hid_sink *link)
{
	if ((active_sink != NULL && active_sink->isolated) || (link != NULL && link->isolated)) {
		suppressed = held_last; /* held now: not re-pressed on the new link */
	}
	host_link_release(active_sink);
	host_link_release_mouse(active_sink);
	host_link_release_gamepad(active_sink);
	host_link_release_aux(link);
	if (link != NULL) {
		LOG_INF("Host link -> %s", link->name);
	}
	active_sink = link;
	if (link_observer != NULL) {
		link_observer(link);
	}
}

/* @p link carries no keyboard report (a mouse whose board turned hid_kbd off): the
 * state is dropped, and nothing is owed. A build with the USB keyboard has no such
 * link. */
static inline bool host_link_no_keyboard(const struct remappr_hid_sink *link)
{
	return !IS_ENABLED(CONFIG_REMAPPR_HID) && link->submit == NULL;
}

#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
/* Drive @p state onto the active link. @return the sink's submit() result, or
 * HOST_LINK_DROPPED when no sink was left to take it. */
static int host_link_drive(const struct remappr_kbd_state *state)
{
	/* Drive the highest-priority healthy link; if it cannot deliver (its host
	 * is not draining its endpoint), cool it down and fall through to the
	 * next-ready transport so a degraded node keeps typing on whatever host
	 * link still works. Bounded: each failure removes one candidate from
	 * host_link_pick(), which returns NULL once every ready link is cooling. */
	for (uint8_t attempt = 0; attempt <= sink_count; attempt++) {
		const struct remappr_hid_sink *link = host_link_pick();
		int err;

		if (link != active_sink) {
			host_link_switch_to(link);
		}

		if (link == NULL) {
			return HOST_LINK_DROPPED; /* nobody (left) to type to */
		}
		if (host_link_no_keyboard(link)) {
			return 0;
		}

		const struct remappr_kbd_state out = host_link_unsuppressed(state);

		host_link_load(link, &out);
		err = link->submit();

		if (host_link_delivery_failed(err) && link->waking != NULL && link->waking()) {
			/* The host is waking (remote wakeup pending): the replay
			 * re-drives this state on it once the bus resumes. Neither
			 * a stall nor a reason to type on a fallback host. */
			return -EAGAIN;
		}
		if (err == -ENOMEM && host_link_note_busy(link)) {
			/* Busy, not dead: stay on this link. The report is not
			 * taken, so the replay re-drives it shortly. */
			return -EAGAIN;
		}
		if (host_link_delivery_failed(err)) {
			host_link_mark_stalled(link, k_uptime_get_32());
			LOG_WRN("Host link %s cannot deliver (%d) — falling through",
				link->name, err);
			continue; /* re-pick: this link is now skipped */
		}

		host_link_clear_stall(link);
		if (err && err != -EAGAIN) {
			LOG_WRN("Report submit failed on active link (%d)", err);
		}
		return err;
	}
	return -EAGAIN; /* every ready link stalled this round */
}
#else
static int host_link_drive(const struct remappr_kbd_state *state)
{
	const struct remappr_hid_sink *link = host_link_pick();
	int err;

	if (link != active_sink) {
		host_link_switch_to(link);
	}

	if (link == NULL) {
		return HOST_LINK_DROPPED; /* nobody to type to */
	}
	if (host_link_no_keyboard(link)) {
		return 0;
	}

	const struct remappr_kbd_state out = host_link_unsuppressed(state);

	host_link_load(link, &out);
	err = link->submit();
	if (err && err != -EAGAIN) {
		LOG_WRN("Report submit failed on active link (%d)", err);
	}
	return err;
}
#endif /* CONFIG_REMAPPR_HOST_LINK_HEALTH */

int remappr_host_link_submit(const struct remappr_kbd_state *state)
{
	int err;

	(void)k_mutex_lock(&host_link_lock, K_FOREVER);
	host_link_flush_owed();
	host_link_retry_aux();
	err = host_link_drive(state);
	held_last = *state;
	host_link_track(state, err);
	(void)k_mutex_unlock(&host_link_lock);
	return (err == HOST_LINK_DROPPED) ? 0 : err; /* a drop is not an error */
}

bool remappr_host_link_replay_due(void)
{
	if (host_link_aux_retry_due()) {
		return true; /* the re-submit retries a lost media/pointer release */
	}
#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
	if (host_link_owed_due()) {
		return true; /* the re-submit pays a cooled link's owed release */
	}
#endif
#if CONFIG_REMAPPR_HOST_LINK_REPLAY_MS > 0
	return replay_stale && (int32_t)(k_uptime_get_32() - replay_due_ms) >= 0;
#else
	return false;
#endif
}

bool remappr_host_link_replay_pending(void)
{
#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
	for (uint8_t i = 0; i < sink_count; i++) {
		if (sink_owed[i] != 0U) {
			return true;
		}
	}
#endif
#if CONFIG_REMAPPR_HOST_LINK_REPLAY_MS > 0
	if (replay_stale) {
		return true;
	}
#endif
	return aux_retry_kinds != 0U;
}

static void host_link_consumer_locked(uint16_t usage)
{
	const struct remappr_hid_sink *link = host_link_pick();

	if (link == NULL || link->consumer == NULL) {
		return;
	}
	int err = link->consumer(usage);

	/* A newer press replaces any owed release; a failed release is owed. */
	host_link_note_failed_release(link, HOST_LINK_REL_CONSUMER, usage == 0U ? err : 0);
	held_consumer = usage; /* 0 clears the held state on a release edge */
	if (usage != 0U) {
		aux_link = link;
	}
}

void remappr_host_link_consumer(uint16_t usage)
{
	(void)k_mutex_lock(&host_link_lock, K_FOREVER);
	host_link_retry_aux();
	host_link_consumer_locked(usage);
	(void)k_mutex_unlock(&host_link_lock);
}

static void host_link_sysctrl_locked(uint16_t usage)
{
	const struct remappr_hid_sink *link = host_link_pick();

	if (link == NULL || link->sysctrl == NULL) {
		return;
	}
	int err = link->sysctrl(usage);

	host_link_note_failed_release(link, HOST_LINK_REL_SYSCTRL, usage == 0U ? err : 0);
	held_sysctrl = usage;
	if (usage != 0U) {
		aux_link = link;
	}
}

void remappr_host_link_sysctrl(uint16_t usage)
{
	(void)k_mutex_lock(&host_link_lock, K_FOREVER);
	host_link_retry_aux();
	host_link_sysctrl_locked(usage);
	(void)k_mutex_unlock(&host_link_lock);
}

static void host_link_mouse_locked(const struct remappr_radio_mouse *report)
{
	const struct remappr_hid_sink *link = host_link_pick();

	/* Same USB -> dongle -> BLE pick as the keyboard report. A pointer node
	 * runs no keyboard submit, so this path owns the active-link switch (and
	 * its outgoing-link release) on such a node. */
	if (link != active_sink) {
		host_link_switch_to(link);
	}
	if (link == NULL || link->mouse == NULL) {
		return; /* no ready link, or the active link has no pointer transport */
	}
	int err = link->mouse(report);

	/* A report with buttons held supersedes an owed release (the host gets
	 * the current state); a failed all-released report is owed. */
	host_link_note_failed_release(link, HOST_LINK_REL_MOUSE,
				      report->buttons == 0U ? err : 0);
}

void remappr_host_link_mouse(const struct remappr_radio_mouse *report)
{
	(void)k_mutex_lock(&host_link_lock, K_FOREVER);
	host_link_retry_aux();
	host_link_mouse_locked(report);
	(void)k_mutex_unlock(&host_link_lock);
}

static int host_link_gamepad_locked(const uint8_t *report)
{
	const struct remappr_hid_sink *link = host_link_pick();

	/* A joystick node runs no keyboard submit either, so like the pointer
	 * path this one owns the active-link switch on such a node. */
	if (link != active_sink) {
		host_link_switch_to(link);
	}
	if (link == NULL || link->gamepad == NULL) {
		return -EAGAIN; /* no ready link with a gamepad transport, yet */
	}
	return link->gamepad(report);
}

int remappr_host_link_gamepad(const uint8_t *report)
{
	if (report == NULL) {
		return -EINVAL;
	}
	(void)k_mutex_lock(&host_link_lock, K_FOREVER);

	int err = host_link_gamepad_locked(report);

	(void)k_mutex_unlock(&host_link_lock);
	return err;
}

const struct remappr_hid_sink *remappr_host_link_active(void)
{
	return active_sink;
}

uint8_t remappr_host_link_own_class(void)
{
	/* Lock-free like remappr_host_link_active(): the registry is fixed after
	 * init and ready() reads transport state; callers hold their own locks. */
	uint8_t best = 0U;

	for (uint8_t i = 0; i < sink_count; i++) {
		if (sinks[i]->priority != REMAPPR_HID_SINK_PRIO_CLUSTER_UPLINK &&
		    sinks[i]->priority > best && sinks[i]->ready()) {
			best = sinks[i]->priority;
		}
	}
	return best;
}

bool remappr_host_link_own_ready(void)
{
	return remappr_host_link_own_class() != 0U;
}

void remappr_host_link_set_observer(void (*cb)(const struct remappr_hid_sink *active))
{
	link_observer = cb;
}

#if defined(CONFIG_ZTEST)
/* Test-only seam: clear the registry + active/observer state between cases. */
void remappr_host_link_reset_for_test(void)
{
	for (uint8_t i = 0; i < HOST_LINK_MAX_SINKS; i++) {
		sinks[i] = NULL;
#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
		sink_stall_until[i] = 0U;
		sink_owed[i] = 0U;
		sink_busy[i] = 0U;
#endif
	}
	sink_count = 0;
	active_sink = NULL;
	held_last = (struct remappr_kbd_state){0};
	suppressed = (struct remappr_kbd_state){0};
	aux_link = NULL;
	held_consumer = 0U;
	held_sysctrl = 0U;
	aux_retry_link = NULL;
	aux_retry_kinds = 0U;
	link_observer = NULL;
#if CONFIG_REMAPPR_HOST_LINK_REPLAY_MS > 0
	replay_host = (struct remappr_kbd_state){0};
	replay_stale = false;
	replay_backoff_ms = 0U;
#endif
}
#endif
