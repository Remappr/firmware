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
 * SPDX-License-Identifier: Apache-2.0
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

/* Internal "no sink took it" result of host_link_drive(): positive so it can
 * never collide with a sink's -errno. The public submit maps it to 0. */
#define HOST_LINK_DROPPED 1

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
			return;
		}
	}
}

/* True while @p link is cooling down after failing to deliver. */
static bool host_link_sink_stalled(const struct remappr_hid_sink *link)
{
	uint32_t now = k_uptime_get_32();

	for (uint8_t i = 0; i < sink_count; i++) {
		if (sinks[i] == link) {
			return host_link_stalled(i, now);
		}
	}
	return false;
}

/* A delivery failure from a link pick() thought was ready: the non-blocking HID
 * submit could not hand the report to a draining host. -EAGAIN is the credit
 * stall signal; -ENOMEM is a raw pool exhaustion (defensive — the credit meter
 * should preclude it, but a mock or a future transport may return it). */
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
	 * a pointer node registers a sink with that triplet NULL and mouse set. */
	has_kbd = sink->set_key != NULL && sink->set_modifiers != NULL &&
		  sink->submit != NULL;
	any_kbd = sink->set_key != NULL || sink->set_modifiers != NULL ||
		  sink->submit != NULL;
	if ((any_kbd && !has_kbd) || (!has_kbd && sink->mouse == NULL)) {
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

/* True when a release on @p s should clear its pending state but skip the
 * submit: under link health, a sink cooling down for not delivering would only
 * fail the release too — after another full submit timeout on this thread, or,
 * for a blocking pointer submit, never. It gets the full state when re-probed. */
static bool host_link_skip_release_submit(const struct remappr_hid_sink *s)
{
#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
	return host_link_sink_stalled(s);
#else
	ARG_UNUSED(s);
	return false;
#endif
}

/* Release every key on the sink we are leaving so a switch cannot strand a held
 * key there (a transport that keeps its last state across a drop and replays it
 * at link-up is scrubbed too). */
static void host_link_release(const struct remappr_hid_sink *s)
{
	static const struct remappr_kbd_state released; /* every key up */

	if (s == NULL || s->set_key == NULL || s->submit == NULL) {
		return; /* nothing, or a pointer-only sink with no keyboard state */
	}
	host_link_load(s, &released);
	if (!host_link_skip_release_submit(s)) {
		(void)s->submit();
	}
}

/* Release a held media / system-control key on the link we are leaving so it
 * cannot stick on a transport the host is no longer reading. @p keep is the
 * link we are switching to — nothing is released if the held aux key already
 * lives there. */
static void host_link_release_aux(const struct remappr_hid_sink *keep)
{
	if (aux_link == NULL || aux_link == keep) {
		return;
	}
	if (!host_link_skip_release_submit(aux_link)) {
		if (held_consumer != 0U && aux_link->consumer != NULL) {
			(void)aux_link->consumer(0);
		}
		if (held_sysctrl != 0U && aux_link->sysctrl != NULL) {
			(void)aux_link->sysctrl(0);
		}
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
	static const struct remappr_radio_mouse released = {0};

	if (s == NULL || s->mouse == NULL || host_link_skip_release_submit(s)) {
		return;
	}
	(void)s->mouse(&released);
}

/* Switch the active link, releasing every report kind on the outgoing sink
 * first — keyboard keys, a held pointer button, and a held media/system key —
 * so no state is stranded on a transport the host is no longer reading. Shared
 * by the keyboard and pointer submit paths, which both own active_sink. Each
 * release is a no-op on a sink that lacks that report kind. */
static void host_link_switch_to(const struct remappr_hid_sink *link)
{
	host_link_release(active_sink);
	host_link_release_mouse(active_sink);
	host_link_release_aux(link);
	if (link != NULL) {
		LOG_INF("Host link -> %s", link->name);
	}
	active_sink = link;
	if (link_observer != NULL) {
		link_observer(link);
	}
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

		host_link_load(link, state);
		err = link->submit();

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

	host_link_load(link, state);
	err = link->submit();
	if (err && err != -EAGAIN) {
		LOG_WRN("Report submit failed on active link (%d)", err);
	}
	return err;
}
#endif /* CONFIG_REMAPPR_HOST_LINK_HEALTH */

int remappr_host_link_submit(const struct remappr_kbd_state *state)
{
	int err = host_link_drive(state);

	host_link_track(state, err);
	return (err == HOST_LINK_DROPPED) ? 0 : err; /* a drop is not an error */
}

bool remappr_host_link_replay_due(void)
{
#if CONFIG_REMAPPR_HOST_LINK_REPLAY_MS > 0
	return replay_stale && (int32_t)(k_uptime_get_32() - replay_due_ms) >= 0;
#else
	return false;
#endif
}

void remappr_host_link_consumer(uint16_t usage)
{
	const struct remappr_hid_sink *link = host_link_pick();

	if (link == NULL || link->consumer == NULL) {
		return;
	}
	(void)link->consumer(usage);
	held_consumer = usage; /* 0 clears the held state on a release edge */
	if (usage != 0U) {
		aux_link = link;
	}
}

void remappr_host_link_sysctrl(uint16_t usage)
{
	const struct remappr_hid_sink *link = host_link_pick();

	if (link == NULL || link->sysctrl == NULL) {
		return;
	}
	(void)link->sysctrl(usage);
	held_sysctrl = usage;
	if (usage != 0U) {
		aux_link = link;
	}
}

void remappr_host_link_mouse(const struct remappr_radio_mouse *report)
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
	(void)link->mouse(report);
}

const struct remappr_hid_sink *remappr_host_link_active(void)
{
	return active_sink;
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
#endif
	}
	sink_count = 0;
	active_sink = NULL;
	aux_link = NULL;
	held_consumer = 0U;
	held_sysctrl = 0U;
	link_observer = NULL;
#if CONFIG_REMAPPR_HOST_LINK_REPLAY_MS > 0
	replay_host = (struct remappr_kbd_state){0};
	replay_stale = false;
	replay_backoff_ms = 0U;
#endif
}
#endif
