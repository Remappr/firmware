/*
 * Remappr cluster_node — a minimal node_bus host for the cluster simulator
 * (architecture plan §35). Runs the node_bus subsystem over native-pty-uart
 * ports so N of these processes, wired by tools/cluster_sim, exercise the join
 * pipeline, framing and input forwarding end-to-end before hardware exists.
 *
 * Role is compile-time (CONFIG_REMAPPR_NODE_BUS_MAIN): the main consumes input
 * locally and logs every delivered event ("INPUT src=.. id=.. p=..") so the
 * harness can assert end-to-end delivery; a child periodically submits a synthetic
 * key event once any port has joined, which node_bus forwards upstream.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/node_bus.h>

#if IS_ENABLED(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif

#if IS_ENABLED(CONFIG_REMAPPR_HAPTIC_SVC)
#include <remappr/haptic_svc.h>
#endif

#if IS_ENABLED(CONFIG_REMAPPR_OLED)
#include <remappr/oled.h>
#include <string.h>
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
#include "seed_config.h"
#endif

LOG_MODULE_REGISTER(cluster_node, LOG_LEVEL_INF);

static void on_input(const struct remappr_input_event *ev, void *user)
{
	ARG_UNUSED(user);
	LOG_INF("INPUT src=%u id=0x%04x p=%d", ev->src, ev->input_id,
		ev->pressed);
}

static bool any_port_ready(void)
{
	for (uint8_t i = 0; i < remappr_node_bus_port_count(); i++) {
		if (remappr_node_bus_port_ready(i)) {
			return true;
		}
	}
	return false;
}

int main(void)
{
	int err;

	LOG_INF("cluster_node boot (role=%s)",
		IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_MAIN) ? "main" : "node");

	remappr_node_bus_set_input_sink(on_input, NULL);

	err = remappr_node_bus_init();
	if (err) {
		LOG_ERR("node_bus init failed (%d)", err);
		return err;
	}

#if IS_ENABLED(CONFIG_REMAPPR_RGB_LED)
	/* Every node renders RGB locally; the main floods the synced state (§7). */
	if (remappr_rgb_led_init() == 0) {
		LOG_INF("rgb_led up");
	}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_HAPTIC_SVC)
	/* Every node can actuate haptics from a flooded HAPTIC_TRIGGER (§7). */
	if (remappr_haptic_init() == 0) {
		LOG_INF("haptic up");
	}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_OLED)
	/* Every node renders flooded DISPLAY_DATA on its OLED (§7). */
	if (remappr_oled_init() == 0) {
		LOG_INF("oled up");
	}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	/* The designated main seeds the authoritative cluster config (§19); the
	 * join pipeline replicates it down the line to every satellite. */
	if (IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_MAIN)) {
		uint8_t seed[64];
		size_t len = seed_config_build(seed, sizeof(seed), 1);

		if (len && remappr_node_bus_load_config(seed, len) == 0) {
			LOG_INF("SEED config loaded -> v%u crc 0x%08x",
				remappr_node_bus_config_version(),
				remappr_node_bus_config_crc());
		} else {
			LOG_ERR("SEED config load failed");
		}
	}
#endif

	if (IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_MAIN)) {
#if IS_ENABLED(CONFIG_REMAPPR_RGB_LED)
		/* Flood a default cluster-synced effect once the bus is up so every
		 * node renders it in phase (§7). A real main would drive this from
		 * the active profile / a SET_RGB control verb. */
		struct remappr_rgb_sync rgb = {
			.effect = REMAPPR_RGB_RAINBOW,
			.hue = 0, .sat = 255, .val = 128, .speed = 64,
		};

		k_sleep(K_MSEC(500));
		(void)remappr_rgb_led_set(&rgb);
		LOG_INF("RGB_SYNC flooded (effect=rainbow)");
#endif
#if IS_ENABLED(CONFIG_REMAPPR_HAPTIC_SVC)
		/* One double-click so every node pulses its actuator (§7). */
		struct remappr_haptic_trigger hap = {
			.effect = REMAPPR_HAPTIC_DOUBLE_CLICK, .intensity = 200,
		};

		(void)remappr_haptic_fire(&hap);
		LOG_INF("HAPTIC_TRIGGER flooded (effect=double-click)");
#endif
#if IS_ENABLED(CONFIG_REMAPPR_OLED)
		/* Push a couple of status lines so every node's OLED shows them (§7). */
		struct remappr_display_data line = {
			.slot = 0, .flags = REMAPPR_DISPLAY_FLAG_CLEAR,
		};

		line.len = (uint8_t)strlen("Remappr");
		memcpy(line.text, "Remappr", line.len);
		(void)remappr_oled_show(&line);

		line.slot = 1;
		line.flags = 0;
		line.len = (uint8_t)strlen("cluster up");
		memcpy(line.text, "cluster up", line.len);
		(void)remappr_oled_show(&line);
		LOG_INF("DISPLAY_DATA flooded (2 slots)");
#endif
		/* The main just consumes + logs forwarded input. */
		k_sleep(K_FOREVER);
		return 0;
	}

	/* Child: once joined, emit a synthetic key event stream upstream. The
	 * input_id is keyed off the node-id so the main can tell each child's
	 * events apart — a leaf's events reaching the main prove multi-hop input
	 * forwarding through a relay (§12). */
	uint8_t seq = 0;
	const uint16_t my_input_id =
		(uint16_t)(0x0001 + CONFIG_REMAPPR_NODE_BUS_NODE_ID);

	while (true) {
		if (any_port_ready()) {
			struct remappr_input_event ev = {
				.kind = REMAPPR_INPUT_KEY,
				.pressed = true,
				.seq = seq & 0x7,
				.input_id = my_input_id,
			};

			(void)remappr_node_bus_submit_input(&ev);
			LOG_INF("submit press id=0x%04x seq=%u", ev.input_id, seq);
			k_sleep(K_MSEC(50));

			ev.pressed = false;
			(void)remappr_node_bus_submit_input(&ev);
			seq++;
		}
		k_sleep(K_MSEC(500));
	}

	return 0;
}
