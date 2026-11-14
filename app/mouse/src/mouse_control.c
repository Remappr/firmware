/*
 * Remappr mouse — control plane transports (device-config plan, step 3): the
 * vendor-HID control interface on USB, and control frames relayed by the dongle
 * over the 2.4 GHz link (RUCP §6). Both feed the device-config service, which
 * answers the config verbs and the MOUSE verbs mouse_config.c wires.
 *
 * Polled from the report loop, so a COMMIT applies on the thread that owns the
 * motion settings. No §19 session: like the dongle, the mouse is configured by
 * whoever holds it (USB) or its bonded dongle (relay).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/logging/log.h>

#include "mouse_config.h"

LOG_MODULE_DECLARE(remappr_mouse_cfg);

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)

#include <remappr/control_frag.h>
#include <remappr/device_config.h>
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h>
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

/* One request fits one frame; a universal reply (a manifest, a config chunk)
 * may not, so it is built whole here and sent as a §9.2 FRAG chain. */
#define FRAME_CAP    64U
#define DISPATCH_CAP 320U

typedef size_t (*dispatch_fn)(const uint8_t *req, size_t len, uint8_t *resp,
			      size_t resp_cap);

static void serve(const uint8_t *req, int n, dispatch_fn dispatch,
		  int (*send)(const uint8_t *, size_t))
{
	static uint8_t resp[DISPATCH_CAP];
	size_t rlen = dispatch(req, (size_t)n, resp, sizeof(resp));

	if (rlen == 0U) {
		return;
	}
	int err = remappr_control_frag_send(resp, rlen, FRAME_CAP, send);

	if (err && err != -EAGAIN && err != -ENOTCONN) {
		LOG_WRN("Control reply not sent (%d)", err);
	}
}

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
static int radio_reply(const uint8_t *frame, size_t len)
{
	return remappr_radio_send_ctrl_reply(frame, len);
}
#endif

void mouse_control_poll(void)
{
	uint8_t req[FRAME_CAP];
	int n = 0;

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Every queued request, not one per pass: the loop sleeps until the
	 * next wake, and one wake may stand for several requests. */
	while ((n = remappr_control_usb_poll(req, sizeof(req))) > 0) {
		serve(req, n, remappr_device_config_dispatch, remappr_control_usb_send);
	}
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* Relayed by the dongle: the target is our short-id, vouched for by the
	 * radio session, so only this leg uses the relayed entry. */
	while ((n = remappr_radio_poll_ctrl(req, sizeof(req))) > 0) {
		serve(req, n, remappr_device_config_dispatch_relayed, radio_reply);
	}
#endif
	ARG_UNUSED(req);
	ARG_UNUSED(n);
}

#else /* !CONFIG_REMAPPR_DEVICE_CONFIG */

void mouse_control_poll(void)
{
}

#endif /* CONFIG_REMAPPR_DEVICE_CONFIG */
