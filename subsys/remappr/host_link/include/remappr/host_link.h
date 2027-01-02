/*
 * Remappr host-link arbiter (universal node system plan §4.2).
 *
 * Exactly ONE transport carries the keyboard report at a time, picked by
 * priority: USB, then the 2.4 GHz dongle, then BLE. A node plugged into a host
 * by USB while still paired to a dongle would otherwise type twice on that host
 * (once per path). This is the Strategy Context over the remappr_hid_sink
 * strategies (hid_sink.h): it holds the active sink, and on a priority change it
 * releases every key on the sink it is leaving (so a switch cannot strand a held
 * key) before driving the new one.
 *
 * Threading: the arbiter is not internally locked. Callers drive it from the one
 * report-owning context (the keyboard_node engine thread, or the node-bus RX
 * thread under the master's report lock) — exactly the single-writer model the
 * transports already require. Link-state changes observed from other threads
 * (USB ISR, BT RX, radio service) must not call submit directly; they influence
 * the pick only through each sink's ready() at the next submit.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HOST_LINK_H_
#define REMAPPR_HOST_LINK_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/hid_sink.h>

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_kbd_state;

/**
 * Register a transport sink. Idempotent per instance; call once per transport at
 * boot before the first submit. Sinks are stored by pointer (must be static).
 * @return 0 on success, -ENOMEM if the registry is full, -EINVAL if @p sink or a
 * required op is NULL.
 */
int remappr_host_link_register(const struct remappr_hid_sink *sink);

/**
 * Register the built-in USB / BLE / 2.4 GHz radio sinks that are compiled into
 * this image (each is gated on its transport's Kconfig). Call once at boot. A
 * no-op on a build with no HID transport (e.g. the native_sim contract test,
 * which registers its own mock sinks instead).
 */
void remappr_host_link_register_builtins(void);

/**
 * Drive the settled keyboard state onto the single highest-priority ready sink.
 * On a change of active sink, all keys are released on the outgoing sink and the
 * link-change observer (if any) fires. With no ready sink the report is dropped —
 * there is nobody to type to.
 *
 * @return the active sink's submit() result (0 / -EAGAIN / errno), or 0 when no
 * sink is ready.
 */
int remappr_host_link_submit(const struct remappr_kbd_state *state);

/**
 * True when the last submitted keyboard state reached no host, differs from what
 * a host last accepted, and its CONFIG_REMAPPR_HOST_LINK_REPLAY_MS backoff has
 * elapsed. The caller then re-submits its CURRENT state (not a cached copy), so
 * a dropped release cannot leave a key held on the host. Cheap; meant to be
 * polled every run-loop tick. With the replay disabled (0) it is false, except:
 *
 * Under CONFIG_REMAPPR_HOST_LINK_HEALTH it is also true when a link the arbiter
 * fell away from while it was cooling down still owes its host a release (the
 * key it last took stays held there) and that link has cooled down and is
 * ready. The re-submit delivers the owed release first, then drives the state.
 */
bool remappr_host_link_replay_due(void);

/**
 * True while a keyboard report is stale or a release is owed, due yet or not: a run
 * loop with no poll of its own then has to keep asking remappr_host_link_replay_due().
 */
bool remappr_host_link_replay_pending(void);

/**
 * Route a Consumer-page (media) usage out the one active host link, full-state
 * (0 = release), so a media key follows the same USB -> 2.4 GHz -> BLE
 * arbitration as the keyboard report. No-op on a sink with no consumer transport.
 * A usage held across a link switch is released on the outgoing link (it is not
 * replayed on the new one — the next press re-engages it), so it cannot stick on
 * a transport the host is no longer reading.
 */
void remappr_host_link_consumer(uint16_t usage);

/** Route a Generic-Desktop system-control usage the same way (0 = release),
 *  including release-on-switch of a held usage. */
void remappr_host_link_sysctrl(uint16_t usage);

/**
 * Route a coalesced pointer (mouse) report out the one active host link, so a
 * standalone pointer node's output follows the same USB -> 2.4 GHz -> BLE
 * arbitration as the keyboard report instead of fanning to every transport at
 * once. No-op on a sink with no pointer transport (@ref remappr_hid_sink::mouse
 * NULL). On a link switch the outgoing link is sent a zeroed report so a held
 * button cannot stick on a transport the host is no longer reading.
 */
void remappr_host_link_mouse(const struct remappr_radio_mouse *report);

/**
 * Route a gamepad report (the joystick's 17-byte USB report, verbatim) out the
 * one active host link — the same USB -> 2.4 GHz -> BLE pick (input-layout
 * plan §7). No-op on a sink with no gamepad transport (@ref
 * remappr_hid_sink::gamepad NULL). On a link switch the outgoing link is sent
 * the neutral report so a deflected stick cannot stay deflected there.
 * @return the sink's result (0 = taken), or -EAGAIN when no ready link has a
 *         gamepad transport — the caller keeps the state and tries again.
 */
int remappr_host_link_gamepad(const uint8_t *report);

/** @return the currently active sink, or NULL if none is ready. */
const struct remappr_hid_sink *remappr_host_link_active(void);

/**
 * @return true when a host link of this node's own (any sink but the cluster
 * uplink) is ready right now. Unlike @ref remappr_host_link_active, which
 * moves only when a report is sent, this holds on an idle node too.
 */
bool remappr_host_link_own_ready(void);

/**
 * @return the class (enum remappr_transport_class, the sinks' priority) of the
 * best host link of this node's own that is ready right now, or 0 (NONE). The
 * cluster uplink does not count. The election scores a half by it (§6).
 */
uint8_t remappr_host_link_own_class(void);

/**
 * Observer fired whenever the active link changes (including to NULL). Used for
 * the "Host link -> X" log, status LED/RGB, and diagnostics. At most one
 * observer; passing NULL clears it. @p active is the new active sink or NULL.
 */
void remappr_host_link_set_observer(void (*cb)(const struct remappr_hid_sink *active));

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HOST_LINK_H_ */
