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
 *     forget the dongle).
 *
 * The image keeps its control core (its own, or the device-config service's)
 * and hands it over once. Not thread-safe: call everything from the thread
 * that owns the state a COMMIT changes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_DEVICE_RUNTIME_H_
#define REMAPPR_DEVICE_RUNTIME_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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
 * their target node.
 */
void remappr_device_runtime_control_serve(enum remappr_device_runtime_transport from,
					  const uint8_t *req, size_t len,
					  remappr_device_runtime_send_fn send);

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
 * Forget the bonded dongle and re-arm for a fresh pair. @return 0 when queued,
 * -ENOTSUP on an image without a radio link, else the radio's error.
 */
int remappr_device_runtime_unpair(void);

/**
 * Run a system action (REMAPPR_SYS_*) that needs no host link: show the charge
 * (BATTERY_SHOW), forget the dongle (UNPAIR). @return true when @p action is
 * one of them, false when it is the image's own to route.
 */
bool remappr_device_runtime_system_action(uint8_t action);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DEVICE_RUNTIME_H_ */
