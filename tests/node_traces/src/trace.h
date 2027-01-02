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

/* Put @p config in flash as an earlier firmware left it: no check of a push. Before
 * the first boot(). */
void store(void (*config)(struct bb *b));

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

#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
/* The stick's wipers, 0 to 100 % of their travel; 50 is at rest. */
void stick(uint8_t x, uint8_t y);
#endif

#if defined(CONFIG_REMAPPR_NODE_BUS)
/* Boot with the first @p count of the node's two members already joined. */
void boot_with_members(unsigned int count);

/* A member joins (again); it leaves by its plug, or because it stops talking. */
void member_join(unsigned int member);
void member_unplug(unsigned int member);
void member_silent(unsigned int member);

/* What the node's greeting offers that member (REMAPPR_NODE_CAP_*). */
uint32_t member_hears_caps(unsigned int member);

/* What a member sends: resolved usages (0 = none held), a mouse key's edge. */
void member_key(unsigned int member, uint8_t usage, bool pressed);
void member_media(unsigned int member, uint16_t usage);
void member_system(unsigned int member, uint16_t usage);
void member_pointer(unsigned int member, uint8_t op, uint8_t code, bool pressed);
/* Member 0's own mouse. */
void member_button(uint8_t button, bool pressed);
void member_motion(int8_t dx, int8_t dy);
void member_scroll(int8_t wheel, int8_t hwheel);
#if defined(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
/* What a member's gamepad holds now. The member repeats it, as the bus does. */
void member_pad(unsigned int member, uint32_t buttons, uint8_t hat, int16_t x, int16_t y);
#endif
/* Any input record, unrecorded, made @p age_ms ago (0 = it does not say when). */
void member_sends(unsigned int member, uint8_t kind, uint16_t id, bool pressed, uint32_t age_ms);
/* The list of held keys a member repeats, which repairs a lost edge. */
void member_lists_held(unsigned int member, const uint8_t *usages, uint8_t count);

/* Another node wins the election, or the node wins it back. */
void rival_coordinator(bool present);
#endif

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* What a member that sends positions says of itself when it joins. */
struct member_inputs {
	uint8_t rows;
	uint8_t cols;
	uint8_t encoders;
	uint8_t sliders;
	uint8_t side; /* REMAPPR_SIDE_* */
};

/* From its next join on, the member sends its own positions, not usages. */
void member_has(unsigned int member, struct member_inputs has);
void member_position(unsigned int member, uint16_t pos, bool pressed);
/* The same, pressed or let go @p age_ms before it arrives. */
void member_late(unsigned int member, uint16_t pos, bool pressed, uint32_t age_ms);
void member_turns(unsigned int member, uint8_t encoder, bool clockwise);
void member_slides(unsigned int member, uint8_t slider, uint8_t to);

/* Which half the node is (REMAPPR_SIDE_*), over the control interface. */
void set_side(uint8_t side);
/* Record where the app is told each node's positions start, and how many inputs
 * found no place. */
void show_places(void);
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
