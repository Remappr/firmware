/*
 * Remappr device runtime — what every node image (keyboard, mouse, joystick)
 * does the same way around its own control core (universal device model §4.1):
 *
 *   - the control transports: requests from the USB and BLE control interfaces
 *     and from the dongle relay go into the control core, replies go back out,
 *     an oversized universal reply as a §9.2 FRAG chain;
 *   - control auth (§19) on those transports when the build has it: one session
 *     shared by all of them, the host-bond policy, the presence bind window;
 *   - the system actions a node does without its host link (show the battery,
 *     forget the dongle);
 *   - the input callback's side of the image's input queue: a put that never
 *     blocks the driver, and the releases a full queue still owes.
 *
 * The image keeps its control core (its own, or the device-config service's)
 * and hands it over once. Not thread-safe: call everything from the thread
 * that owns the state a COMMIT changes.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_DEVICE_RUNTIME_H_
#define REMAPPR_DEVICE_RUNTIME_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include <remappr/control.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Where a control request came from. With control auth each one is a
 *  separate owner of the one session (§19). */
enum remappr_device_runtime_transport {
	REMAPPR_DEVICE_RUNTIME_USB,   /**< the USB control interface */
	REMAPPR_DEVICE_RUNTIME_BLE,   /**< the BLE control service */
	REMAPPR_DEVICE_RUNTIME_RELAY, /**< relayed by the dongle (RUCP §6) */
	REMAPPR_DEVICE_RUNTIME_CLUSTER, /**< relayed by a cluster member (§7.3) */
	REMAPPR_DEVICE_RUNTIME_TRANSPORTS,
};

/** Send one reply frame on a transport: 0, or a negative errno. */
typedef int (*remappr_device_runtime_send_fn)(const uint8_t *frame, size_t len);

#if defined(CONFIG_REMAPPR_CONTROL)

/**
 * Take @p c as the control core the transports feed, and wire control auth
 * into it when the build has it (CONFIG_REMAPPR_CONTROL_AUTH). @p c must be
 * initialized and stay valid for the life of the image.
 *
 * @p presence is the physical-presence reading at boot (a held safe-boot
 * button): true opens the window in which one new host may be bonded. An image
 * with no presence source passes false; a device with no bond still binds the
 * first host. Call once, before the first poll.
 */
void remappr_device_runtime_control_attach(struct remappr_control *c, bool presence);

/**
 * Serve every control request queued on every compiled transport: dispatch it
 * and send the reply. Returns right away when nothing is queued, or before
 * remappr_device_runtime_control_attach().
 */
void remappr_device_runtime_control_poll(void);

/**
 * Serve one request that arrived on @p from, sending the reply through
 * @p send: one frame, or a §9.2 FRAG chain for an oversized universal reply.
 * remappr_device_runtime_control_poll() calls this for the transports it polls;
 * a transport it does not poll hands its frames in here. Only frames off the
 * dongle relay may say REMAPPR_DEVICE_RUNTIME_RELAY: the relay vouches for
 * their target node. Frames off the cluster relay say
 * REMAPPR_DEVICE_RUNTIME_CLUSTER: universal only; writes follow this node's auth.
 */
void remappr_device_runtime_control_serve(enum remappr_device_runtime_transport from,
					  const uint8_t *req, size_t len,
					  remappr_device_runtime_send_fn send);

/**
 * While a request is being served (on the dispatch thread): the frame and the
 * path its reply goes back on, for a verb that answers later (CLUSTER.RELAY).
 * @return false outside a dispatch.
 */
bool remappr_device_runtime_current(const uint8_t **req, size_t *len,
				    remappr_device_runtime_send_fn *send);

#else /* an image without the control protocol has nothing to serve */

static inline void remappr_device_runtime_control_attach(struct remappr_control *c, bool presence)
{
	(void)c;
	(void)presence;
}

static inline void remappr_device_runtime_control_poll(void)
{
}

#endif /* CONFIG_REMAPPR_CONTROL */

/**
 * True while a control session is live and held by a transport other than
 * @p from: a handshake from @p from would be refused (identity link-busy flag).
 * Always false in an image without the runtime's control auth (a dongle).
 */
#if defined(CONFIG_REMAPPR_DEVICE_RUNTIME) && defined(CONFIG_REMAPPR_CONTROL)
bool remappr_device_runtime_link_busy(enum remappr_device_runtime_transport from);
#else
static inline bool remappr_device_runtime_link_busy(enum remappr_device_runtime_transport from)
{
	(void)from;
	return false;
}
#endif

/**
 * Forget the bonded dongle and re-arm for a fresh pair. @return 0 when queued,
 * -ENOTSUP on an image without a radio link, else the radio's error.
 */
int remappr_device_runtime_unpair(void);

/**
 * Back to the factory state, short of the reboot (F7-Q8): wipe the config
 * slots and every setting under "remappr/" (cluster id, key and side, radio
 * and peer bonds, control-auth bonds, calibrations) and "bt/" (BLE bonds).
 * Firmware-update state ("rfw/") stays. @return 0, or a negative errno when a
 * wipe failed (the rest is still done).
 */
int remappr_device_runtime_factory_wipe(void);

/**
 * Run a system action (REMAPPR_SYS_*) that needs no host link: show the charge
 * (BATTERY_SHOW), forget the dongle (UNPAIR), pair the peer (PEER_PAIR), wipe
 * and reboot (FACTORY_RESET). @return true when @p action is one of them,
 * false when it is the image's own to route.
 */
bool remappr_device_runtime_system_action(uint8_t action);

/** The actions remappr_device_runtime_system_action() runs in this build, as a
 *  1 << REMAPPR_SYS_* mask (struct remappr_action_caps verbs). */
#define REMAPPR_DEVICE_RUNTIME_VERBS                                                               \
	(BIT(REMAPPR_SYS_BATTERY_SHOW) | BIT(REMAPPR_SYS_UNPAIR) |                                 \
	 BIT(REMAPPR_SYS_FACTORY_RESET) |                                                          \
	 (IS_ENABLED(CONFIG_REMAPPR_CLUSTER_PEER) ? BIT(REMAPPR_SYS_PEER_PAIR) : 0U))

/**
 * An image's input queue as its input callback sees it. The image defines the
 * message queue (its own event type and depth) and, for inputs that are held
 * (keys, buttons), a bitmap with one bit per such input.
 */
struct remappr_device_runtime_input {
	/** The queue the image's loop drains. */
	struct k_msgq *msgq;
	/** One bit per held input: releases a full queue could not take. NULL
	 *  for an image whose inputs carry no held state. */
	atomic_t *lost;
	/** Events dropped so far (not counting owed releases). */
	atomic_t drops;
};

/**
 * Queue @p evt from an input callback. Never blocks the reporting driver: a
 * full queue drops the event. @p held is the index of the held input the edge
 * belongs to (its bit in `lost`), or -1 for an event with no held state (a
 * motion sample, an encoder detent); @p pressed is the edge's direction.
 *
 * A release that finds the queue full is not lost: its bit is set and the loop
 * is woken, to release it through remappr_device_runtime_input_take_lost()
 * once it has drained what was queued before. A later press of the same input
 * that queues clears the debt. @return true when queued.
 */
bool remappr_device_runtime_input_put(struct remappr_device_runtime_input *in, const void *evt,
				      int held, bool pressed);

/**
 * Take one owed release among the first @p count held inputs. Call from the
 * image's loop after draining the queue, until it returns -1.
 * @return the input's index, or -1 when none is owed.
 */
int remappr_device_runtime_input_take_lost(struct remappr_device_runtime_input *in,
					   uint16_t count);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DEVICE_RUNTIME_H_ */
