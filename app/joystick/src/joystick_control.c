/*
 * Remappr joystick — control plane transport (input-layout plan §4): the
 * vendor-HID control interface on USB, feeding the device-config service,
 * which answers the config verbs and the JOYSTICK verbs joystick_config.c
 * wires. The dongle relay joins with the radio leg (a later step).
 *
 * Polled from the report loop, so a COMMIT applies on the thread that owns the
 * joystick state. No §19 session: like the mouse, the joystick is configured
 * by whoever holds it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: no GoF pattern (-) — rejected — USB control poll mirroring app/mouse/src/mouse_control.c, one transport

#include <errno.h>

#include <zephyr/logging/log.h>

#include "joystick_app.h"

LOG_MODULE_DECLARE(remappr_joystick_cfg);

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG) && defined(CONFIG_REMAPPR_CONTROL_USB)

#include <remappr/control_frag.h>
#include <remappr/control_usb.h>
#include <remappr/device_config.h>

/* One request fits one frame; a universal reply (a manifest, an axis config)
 * may not, so it is built whole here and sent as a §9.2 FRAG chain. */
#define FRAME_CAP    64U
#define DISPATCH_CAP 320U

void joystick_control_poll(void)
{
	static uint8_t resp[DISPATCH_CAP];
	uint8_t req[FRAME_CAP];
	int n = remappr_control_usb_poll(req, sizeof(req));

	if (n <= 0) {
		return;
	}

	size_t rlen = remappr_device_config_dispatch(req, (size_t)n, resp,
						     sizeof(resp));

	if (rlen == 0U) {
		return;
	}

	int err = remappr_control_frag_send(resp, rlen, FRAME_CAP,
					    remappr_control_usb_send);

	if (err && err != -EAGAIN && err != -ENOTCONN) {
		LOG_WRN("Control reply not sent (%d)", err);
	}
}

#else

void joystick_control_poll(void)
{
}

#endif
