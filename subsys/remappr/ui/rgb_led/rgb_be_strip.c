/*
 * Remappr RGB output backend — addressable strip (Zephyr led-strip API).
 * Drives a WS2812 / APA102-class strip bound via the chosen `remappr,led-strip`
 * devicetree node. Built when REMAPPR_RGB_LED_BACKEND_STRIP is selected.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/device.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/logging/log.h>

#include <remappr/rgb_led.h>

LOG_MODULE_DECLARE(remappr_rgb_led, CONFIG_REMAPPR_RGB_LED_LOG_LEVEL);

static const struct device *strip;
static struct led_rgb       buf[CONFIG_REMAPPR_RGB_LED_MAX];

static int be_probe(void)
{
#if DT_HAS_CHOSEN(remappr_led_strip)
	strip = DEVICE_DT_GET(DT_CHOSEN(remappr_led_strip));
	if (!device_is_ready(strip)) {
		strip = NULL;
		return -ENODEV;
	}

	size_t len = led_strip_length(strip);

	return (len > 0) ? (int)len : -ENOTSUP;
#else
	return -ENOTSUP; /* no strip declared: never retry */
#endif
}

static int be_update(const struct remappr_rgb *px, uint16_t count)
{
	if (strip == NULL) {
		return -ENODEV;
	}
	if (count > CONFIG_REMAPPR_RGB_LED_MAX) {
		count = CONFIG_REMAPPR_RGB_LED_MAX;
	}
	for (uint16_t i = 0; i < count; i++) {
		buf[i].r = px[i].r;
		buf[i].g = px[i].g;
		buf[i].b = px[i].b;
	}
	return led_strip_update_rgb(strip, buf, count);
}

static const struct remappr_rgb_backend strip_backend = {
	.name = "led-strip",
	.probe = be_probe,
	.update = be_update,
};

const struct remappr_rgb_backend *remappr_rgb_backend(void)
{
	return &strip_backend;
}
