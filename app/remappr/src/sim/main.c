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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/node_bus.h>
#include <remappr/role_mgr_svc.h>

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
#include <remappr/byte_order.h>
#endif

#if IS_ENABLED(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif

#if IS_ENABLED(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

#if IS_ENABLED(CONFIG_REMAPPR_HAPTIC_SVC)
#include <remappr/haptic_svc.h>
#endif

#if IS_ENABLED(CONFIG_REMAPPR_OLED)
#include <remappr/oled.h>
#include <string.h>
#endif

#if IS_ENABLED(CONFIG_REMAPPR_OTA_SVC)
#include <remappr/ota_svc.h>
#include <zephyr/sys/reboot.h>
#if IS_ENABLED(CONFIG_RETENTION_BOOT_MODE)
#include <zephyr/retention/bootmode.h>
#endif
#if IS_ENABLED(CONFIG_MCUBOOT_IMG_MANAGER)
#include <zephyr/dfu/mcuboot.h>
#endif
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

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
/* The main: every function report, and how often each member let go of what it
 * held, which is what a scenario waits for. */
static void on_fn_report(uint8_t src, const struct remappr_fn_report *r)
{
	static uint32_t held[UINT8_MAX + 1];
	static uint32_t let_go[UINT8_MAX + 1];
	const uint32_t buttons = rd_u32(r->data);

	LOG_INF("FN_REPORT src=%u seq=%u buttons=0x%08x x=%d", src, r->seq, buttons,
		(int16_t)rd_u16(&r->data[REMAPPR_FN_REPORT_GAMEPAD_KEYS_LEN]));
	if (buttons == 0U && held[src] != 0U) {
		LOG_INF("FN_REPORT buttons=0x%08x let go n=%u", held[src], ++let_go[src]);
	}
	held[src] = buttons;
}

/* A child: a gamepad whose button tells its node, and whose stick moves with it. */
static void play_pad(bool pressed)
{
	uint8_t pad[REMAPPR_FN_REPORT_GAMEPAD_LEN] = {[4] = 8U /* hat centred */};

	if (pressed) {
		wr_u32(&pad[0], BIT(CONFIG_REMAPPR_NODE_BUS_NODE_ID % 32));
		wr_u16(&pad[REMAPPR_FN_REPORT_GAMEPAD_KEYS_LEN], 1000U);
	}
	(void)remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, pad, sizeof(pad));
}
#endif

static bool any_port_ready(void)
{
	for (uint8_t i = 0; i < remappr_node_bus_port_count(); i++) {
		if (remappr_node_bus_port_ready(i)) {
			return true;
		}
	}
	return false;
}

#if IS_ENABLED(CONFIG_REMAPPR_OTA_SVC)
/* Real-shaped OTA board hooks (§7/§22). A cluster sim host has no local HID
 * transport, so `prepare` just logs; `enter_dfu` latches the boot-mode retention
 * register (where the board has one) and reboots — on native_sim sys_reboot exits
 * the process, the right "node left to flash" behavior; `confirm_image` confirms
 * the running MCUboot image (no-op where MCUboot isn't the bootloader). */
static void cluster_ota_prepare(void *user)
{
	ARG_UNUSED(user);
	LOG_INF("OTA: prepare (all keys released)");
}

static void cluster_ota_enter_dfu(uint8_t image, uint8_t flags, void *user)
{
	ARG_UNUSED(user);
	LOG_INF("OTA: entering DFU (image %u flags 0x%02x)", image, flags);
#if IS_ENABLED(CONFIG_RETENTION_BOOT_MODE)
	(void)bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
#endif
	sys_reboot(SYS_REBOOT_COLD); /* no return on HW; exits the sim process */
}

static void cluster_ota_confirm(void *user)
{
	ARG_UNUSED(user);
#if IS_ENABLED(CONFIG_MCUBOOT_IMG_MANAGER)
	int rc = boot_write_img_confirmed();

	LOG_INF("OTA: confirm running image (%s)", rc == 0 ? "ok" : "failed");
#else
	LOG_INF("OTA: confirm image (no MCUboot image manager; no-op)");
#endif
}

static const struct remappr_ota_svc_ops cluster_ota_ops = {
	.prepare = cluster_ota_prepare,
	.enter_dfu = cluster_ota_enter_dfu,
	.confirm_image = cluster_ota_confirm,
};
#endif /* CONFIG_REMAPPR_OTA_SVC */

int main(void)
{
	int err;

	LOG_INF("cluster_node boot (role=%s)",
		IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_MAIN) ? "main" : "node");

	remappr_node_bus_set_input_sink(on_input, NULL);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	remappr_node_bus_set_fn_report_sink(on_fn_report);
#endif

	/* §5 one-model/two-transports: the radio link observes the role itself
	 * (subsys/remappr/radio_link/radio_link_role.c), so a live election
	 * promotion/demotion reaches the dongle roster without a re-pair. */

	err = remappr_node_bus_init();
	if (err) {
		LOG_ERR("node_bus init failed (%d)", err);
		return err;
	}

	/* Every node renders RGB, actuates haptics and shows DISPLAY_DATA from the
	 * §7 floods: the UI services the build has start as modules. */
	if (remappr_modules_start(REMAPPR_PERSONALITY_KEYBOARD_NODE) == 0) {
		LOG_INF("modules up");
	}

#if IS_ENABLED(CONFIG_REMAPPR_OTA_SVC)
	/* Every node acts on a flooded BOOTLOADER_COMMAND (§7/§22): enter DFU in a
	 * coordinated window, abort, or confirm the running image. */
	if (remappr_ota_svc_init() == 0) {
		remappr_ota_svc_set_ops(&cluster_ota_ops, NULL);
		LOG_INF("ota up");
	}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	/* The designated main seeds the authoritative cluster config (§19); the
	 * join pipeline replicates it down the line to every follower. */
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
#if IS_ENABLED(CONFIG_REMAPPR_OTA_SVC)
		/* Confirm the running image cluster-wide (§7/§22) so every node
		 * marks its MCUboot image good. CONFIRM is the safe demo — flooding
		 * ENTER_DFU would reboot every node out of the running sim. A real
		 * main drives this from the app's OTA control verb (deferred until
		 * the SMP receive path + signing keys land; see the roadmap). */
		struct remappr_bootloader_command bc = {
			.command = REMAPPR_BL_CONFIRM,
		};

		(void)remappr_ota_command(&bc);
		LOG_INF("BOOTLOADER_COMMAND flooded (confirm)");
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
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
			play_pad(true);
#endif
			LOG_INF("submit press id=0x%04x seq=%u", ev.input_id, seq);
			k_sleep(K_MSEC(50));

			ev.pressed = false;
			(void)remappr_node_bus_submit_input(&ev);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
			play_pad(false);
#endif
			seq++;
		}
		k_sleep(K_MSEC(500));
	}

	return 0;
}
