/*
 * Remappr status LEDs — which board LED shows what, from devicetree.
 *
 * A device's status LEDs are declared in devicetree, one `remappr,status-led`
 * node per LED (dts/bindings/remappr,status-led.yaml): the LED to drive, the
 * status FUNCTION it shows and its timing. No image hardcodes an LED alias or a
 * blink pattern. The image only reports the facts the functions read (link up,
 * pairing window open, a device bonded); the service maps them onto every LED
 * declared for each function.
 *
 * The level of an LED is a pure function of its function, its timing, the
 * reported facts and the time (remappr_status_led_level, lib/ui/feedback/
 * status_led, native_sim-tested). The service (subsys/remappr/ui/status_led)
 * samples it on a work-queue tick and writes the GPIO; the tick runs only
 * while some LED blinks or flashes, and a reported fact restarts it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_STATUS_LED_H_
#define REMAPPR_STATUS_LED_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** What a status LED shows. Order matches the `function` enum of the
 *  remappr,status-led binding (the devicetree string's index). */
enum remappr_status_led_fn {
	/** Blinks while no link is up; solid once one is. Also a "powered and
	 *  running" sign on a device that is not linked. */
	REMAPPR_STATUS_LED_LINK = 0,
	/** On while the pairing window is open. */
	REMAPPR_STATUS_LED_PAIRING = 1,
	/** Lit for flash-ms after a device bonds. */
	REMAPPR_STATUS_LED_BONDED = 2,
	/** Blinks for as long as the firmware runs. */
	REMAPPR_STATUS_LED_HEARTBEAT = 3,
	/** Lit for flash-ms after each reported activity (e.g. a frame from the
	 *  main MCU), so steady traffic reads as a flicker. */
	REMAPPR_STATUS_LED_ACTIVITY = 4,
	/** While the device shows its battery (the show-battery key, or the low
	 *  warning): solid, or blinking when the battery is low. Dark otherwise. */
	REMAPPR_STATUS_LED_BATTERY = 5,
	REMAPPR_STATUS_LED_FN_COUNT,
};

/** One LED's timing (from its devicetree node). */
struct remappr_status_led_timing {
	uint16_t blink_ms; /**< half-period of a blink; 0 = solid on */
	uint16_t flash_ms; /**< how long a one-shot flash stays lit */
};

/** The facts the functions read, as last reported by the image. */
struct remappr_status_led_facts {
	bool link_up;
	bool pairing_open;
	bool bonded_seen;        /**< a bond has happened since boot */
	uint32_t bonded_at_ms;   /**< when the last one did (valid if bonded_seen) */
	bool activity_seen;      /**< activity has been reported since boot */
	uint32_t activity_at_ms; /**< when it last was (valid if activity_seen) */
	bool battery_shown;      /**< the battery has been shown since boot */
	uint32_t battery_at_ms;  /**< when it last was (valid if battery_shown) */
	uint32_t battery_ms;     /**< for how long */
	bool battery_low;        /**< it was low then */
};

/**
 * Pure: whether an LED showing @p fn is lit at @p now_ms (a free-running u32 ms
 * clock; differences are wrap-safe). An unknown @p fn is off.
 */
bool remappr_status_led_level(enum remappr_status_led_fn fn,
			      const struct remappr_status_led_timing *timing,
			      const struct remappr_status_led_facts *facts, uint32_t now_ms);

/**
 * Pure: whether the level of an LED showing @p fn can still change at
 * @p now_ms with time alone (a blink, or a flash or battery show not over
 * yet). When false the level holds until a fact changes, so the service need
 * not sample it.
 */
bool remappr_status_led_animating(enum remappr_status_led_fn fn,
				  const struct remappr_status_led_timing *timing,
				  const struct remappr_status_led_facts *facts, uint32_t now_ms);

/* ---- Service (CONFIG_REMAPPR_STATUS_LED_SVC) ------------------------------ *
 * Callable from any thread; each records the fact and wakes the service tick,
 * which shows it. The service is enabled by any `remappr,status-led` node in the
 * devicetree; without one these are empty inlines, so an image reports its facts
 * unconditionally and a board without status LEDs costs nothing. */

#if defined(CONFIG_REMAPPR_STATUS_LED_SVC)

/** Report whether a link is up (the LINK function). */
void remappr_status_led_link(bool up);

/** Report whether the pairing window is open (the PAIRING function). */
void remappr_status_led_pairing(bool open);

/** Report that a device just bonded (the BONDED function flashes). */
void remappr_status_led_bonded(void);

/** Report activity, e.g. a frame received (the ACTIVITY function flashes). */
void remappr_status_led_activity(void);

/** Show the battery for @p ms (the BATTERY function; blinks when @p low). */
void remappr_status_led_battery(bool low, uint32_t ms);

/** How many status LEDs the devicetree declares (index i = the i-th
 *  `remappr,status-led` node). */
uint8_t remappr_status_led_count(void);

/**
 * Hold the LEDs in @p mask (bit i = LED i) dark whatever their function says;
 * 0 releases them all (the status LED part's "In sleep" setting). While every
 * LED is held the tick stops, so a sleeping device has no LED wakeups.
 */
void remappr_status_led_hold_dark(uint32_t mask);

#else

static inline void remappr_status_led_link(bool up)
{
	(void)up;
}

static inline void remappr_status_led_pairing(bool open)
{
	(void)open;
}

static inline void remappr_status_led_bonded(void)
{
}

static inline void remappr_status_led_activity(void)
{
}

static inline void remappr_status_led_battery(bool low, uint32_t ms)
{
	(void)low;
	(void)ms;
}

#endif /* CONFIG_REMAPPR_STATUS_LED_SVC */

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_STATUS_LED_H_ */
