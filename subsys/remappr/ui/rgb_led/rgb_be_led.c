/*
 * Remappr RGB output backend — RGB LED controller IC (Zephyr led API).
 * Drives an RGB controller (IS31FL3733, LP50xx, PCA963x, …) bound via the
 * chosen `remappr,led-controller` devicetree node: each RGB unit is one led
 * index of three color channels, pushed with led_set_color(). The LED count is
 * the number of child (per-LED) nodes of the controller. Built when
 * REMAPPR_RGB_LED_BACKEND_LEDCTLR is selected.
 *
 * Channel values are passed through as 8-bit (0..255); a controller whose
 * led_set_color() expects a different scale is handled by its own driver.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/device.h>
#include <zephyr/drivers/led.h>
#include <zephyr/logging/log.h>

#include <remappr/rgb_led.h>

LOG_MODULE_DECLARE(remappr_rgb_led, CONFIG_REMAPPR_RGB_LED_LOG_LEVEL);

#if DT_HAS_CHOSEN(remappr_led_controller)
#define LEDCTLR_NODE DT_CHOSEN(remappr_led_controller)
#define LEDCTLR_COUNT DT_CHILD_NUM(LEDCTLR_NODE)
#else
#define LEDCTLR_COUNT 0
#endif

static const struct device *ctlr;

static int be_probe(void)
{
#if DT_HAS_CHOSEN(remappr_led_controller)
	ctlr = DEVICE_DT_GET(LEDCTLR_NODE);
	if (!device_is_ready(ctlr)) {
		ctlr = NULL;
		return -ENODEV;
	}
	return (LEDCTLR_COUNT > 0) ? (int)LEDCTLR_COUNT : -ENOTSUP;
#else
	return -ENOTSUP; /* no controller declared: never retry */
#endif
}

static int be_update(const struct remappr_rgb *px, uint16_t count)
{
	if (ctlr == NULL) {
		return -ENODEV;
	}
	for (uint16_t i = 0; i < count; i++) {
		uint8_t color[3] = {px[i].r, px[i].g, px[i].b};
		int rc = led_set_color(ctlr, i, 3, color);

		if (rc != 0) {
			return rc;
		}
	}
	return 0;
}

static const struct remappr_rgb_backend led_backend = {
	.name = "led-controller",
	.probe = be_probe,
	.update = be_update,
};

const struct remappr_rgb_backend *remappr_rgb_backend(void)
{
	return &led_backend;
}
