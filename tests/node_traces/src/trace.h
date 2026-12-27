/*
 * Input scripts for a node, and the recording of everything it sends
 * (README.md). Nothing here or in the scripts names the node's own code: input
 * goes in at the input devices and control frames, output is read at the USB,
 * BLE, LED strip, motor and power-rail drivers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef TRACE_H_
#define TRACE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/ztest.h>

#include "blob_builder.h" /* from tests/config_blob/src (see CMakeLists) */

struct trace {
	const char *name;
	/* The config the script runs on: pushed in the first runs, already in
	 * flash at power-on in the last. NULL: the parts do it themselves. */
	void (*config)(struct bb *b);
	/* One power-on each. */
	void (*const *parts)(void);
	int num_parts;
};

void trace_play(const struct trace *t);

#define TRACE_DEFINE(_name, _config, ...)                                                          \
	ZTEST(node_traces, test_##_name)                                                           \
	{                                                                                          \
		static void (*const parts[])(void) = {__VA_ARGS__};                                \
		static const struct trace t = {                                                    \
			.name = #_name,                                                            \
			.config = _config,                                                         \
			.parts = parts,                                                            \
			.num_parts = ARRAY_SIZE(parts),                                            \
		};                                                                                 \
		trace_play(&t);                                                                    \
	}

/* A script on one config: TRACE(name, config) { steps }. */
#define TRACE(_name, _config)                                                                      \
	static void script_##_name(void);                                                          \
	TRACE_DEFINE(_name, _config, script_##_name)                                               \
	static void script_##_name(void)

/* A script over several power-ons: each part boots the node itself. */
#define TRACE_PARTS(_name, ...) TRACE_DEFINE(_name, NULL, __VA_ARGS__)

/* ---- steps ----------------------------------------------------------------- */

/* Boot, and let it settle. Time 0 of the recording is after it. */
void boot(void);
void boot_recovery(void);

/* Push @p config over the control interface. */
void push(void (*config)(struct bb *b));

/* Set the base layer over the control interface, as the app does. */
void set_layer(uint8_t layer);
void set_unicode(uint8_t mode);

/* Set the report rate over the control interface. */
void set_rate(uint16_t hz);

/* Time passes. */
void wait(uint32_t ms);

void down(uint16_t pos);
void up(uint16_t pos);
/* down, @p ms, up, @p ms */
void tap(uint16_t pos, uint32_t ms);

/* @p steps detents in one event: + clockwise, - counter-clockwise. */
void turn(unsigned int encoder, int steps);
/* The slider's wiper, 0 to 100 % of its travel. */
void slide(uint8_t percent);
/* Motion from a device that is no encoder of the board. */
void motion(int dx, int dy);

#if defined(CONFIG_REMAPPR_HID_GAMEPAD)
/* The stick's wipers, 0 to 100 % of their travel; 50 is at rest. */
void stick(uint8_t x, uint8_t y);
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
/* A cluster member's own mouse button and motion, as the node bus hands them over. */
void member_button(uint8_t button, bool pressed);
void member_motion(int8_t dx, int8_t dy);
#endif

/* The host stops, or starts again, taking reports. */
void host_ready(bool ready);

/* Also record the live key view the app gets. */
void show_view(void);
/* Also record the LEDs, from what they show now. A script on one config always
 * does. Without a lighting config they run an effect that never settles. */
void show_leds(void);
/* Record what the node says it is: its personality and its inputs. */
void show_node(void);
/* Record the switched rail's level. */
void show_rail(void);
/* From here, times are rounded up to @p ms: they hang on a poll's phase. */
void coarse_time(uint32_t ms, const char *why);
void note(const char *text);

#endif /* TRACE_H_ */
