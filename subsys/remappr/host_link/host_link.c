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

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/host_link.h>
#include <remappr/hid_report.h>

LOG_MODULE_REGISTER(remappr_host_link, CONFIG_REMAPPR_HOST_LINK_LOG_LEVEL);

/* USB + 2.4 GHz + BLE today, with headroom for a future transport. */
#define HOST_LINK_MAX_SINKS 4

static const struct remappr_hid_sink *sinks[HOST_LINK_MAX_SINKS];
static uint8_t sink_count;

/* The sink last selected by remappr_host_link_submit(); the keyboard report
 * path owns switching, exactly as the old engine_report `active` static did. */
static const struct remappr_hid_sink *active_sink;

static void (*link_observer)(const struct remappr_hid_sink *active);

int remappr_host_link_register(const struct remappr_hid_sink *sink)
{
	if (sink == NULL || sink->ready == NULL || sink->set_key == NULL ||
	    sink->set_modifiers == NULL || sink->submit == NULL) {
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

	for (uint8_t i = 0; i < sink_count; i++) {
		const struct remappr_hid_sink *s = sinks[i];

		if (s->ready() && (best == NULL || s->priority > best->priority)) {
			best = s;
		}
	}
	return best;
}

/* Release every key on the sink we are leaving so a switch cannot strand a held
 * key there (a transport that keeps its last state across a drop and replays it
 * at link-up is scrubbed too). */
static void host_link_release(const struct remappr_hid_sink *s)
{
	if (s == NULL) {
		return;
	}
	s->set_modifiers(0);
	for (uint8_t usage = 1; usage <= REMAPPR_KBD_USAGE_MAX; usage++) {
		s->set_key(usage, false);
	}
	(void)s->submit();
}

int remappr_host_link_submit(const struct remappr_kbd_state *state)
{
	const struct remappr_hid_sink *link = host_link_pick();
	int err;

	if (link != active_sink) {
		host_link_release(active_sink);
		if (link != NULL) {
			LOG_INF("Host link -> %s", link->name);
		}
		active_sink = link;
		if (link_observer != NULL) {
			link_observer(link);
		}
	}

	if (link == NULL) {
		return 0; /* nobody to type to — drop the report */
	}

	link->set_modifiers(state->modifiers);
	for (uint8_t usage = 1; usage <= REMAPPR_KBD_USAGE_MAX; usage++) {
		link->set_key(usage, (state->bitmap[usage >> 3] &
				      (1U << (usage & 0x7))) != 0);
	}
	err = link->submit();
	if (err && err != -EAGAIN) {
		LOG_WRN("Report submit failed on active link (%d)", err);
	}
	return err;
}

void remappr_host_link_consumer(uint16_t usage)
{
	const struct remappr_hid_sink *link = host_link_pick();

	if (link != NULL && link->consumer != NULL) {
		(void)link->consumer(usage);
	}
}

void remappr_host_link_sysctrl(uint16_t usage)
{
	const struct remappr_hid_sink *link = host_link_pick();

	if (link != NULL && link->sysctrl != NULL) {
		(void)link->sysctrl(usage);
	}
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
	}
	sink_count = 0;
	active_sink = NULL;
	link_observer = NULL;
}
#endif
