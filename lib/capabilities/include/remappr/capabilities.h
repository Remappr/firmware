/*
 * Remappr capability registry — what a board physically supports (§4).
 *
 * A board declares its hardware capabilities; config validation (and, later,
 * the module manager and role manager) consult them so a config can never ask
 * for hardware the board does not have. The model is a pure bitmask with zero
 * dependencies, so it is unit-tested on native_sim and is safe to use from any
 * tier. The devicetree-backed population of a board's caps lives in the glue
 * (subsys/remappr/capabilities); this header is the pure model only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CAPABILITIES_H_
#define REMAPPR_CAPABILITIES_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward decl: the caps-aware blob validator fills a blob header but this
 * model does not depend on the config_blob codec's other types. */
struct remappr_blob_header;

/**
 * Capability bits. One bit per physical feature a board may expose. The values
 * are an ABI (matched by the host app and by module required-cap masks), so
 * they are append-only — never renumber. Bit 24 is the gamepad/joystick HID
 * interface; bits 25..31 stay reserved for the audio domain (codec, I2S/TDM,
 * mic preamp, phantom power). Reported to the host in GET_PERSONALITY_MAP
 * (docs/plans/input-layout-joystick-plan.md §1).
 */
enum remappr_capability {
	REMAPPR_CAP_USB           = 1u << 0,  /* a USB device controller        */
	REMAPPR_CAP_USB_HID       = 1u << 1,  /* USB HID class available        */
	REMAPPR_CAP_RADIO_2G4     = 1u << 2,  /* proprietary 2.4 GHz radio      */
	REMAPPR_CAP_BLE           = 1u << 3,  /* Bluetooth Low Energy           */
	REMAPPR_CAP_BUTTONS       = 1u << 4,  /* discrete GPIO buttons          */
	REMAPPR_CAP_MATRIX        = 1u << 5,  /* a key-scan matrix              */
	REMAPPR_CAP_ENCODERS      = 1u << 6,  /* rotary encoder(s)              */
	REMAPPR_CAP_SLIDERS       = 1u << 7,  /* analog slider / fader          */
	REMAPPR_CAP_TOUCH         = 1u << 8,  /* touch surface / touchpad       */
	REMAPPR_CAP_POINTER       = 1u << 9,  /* PixArt/trackball motion sensor */
	REMAPPR_CAP_IMU           = 1u << 10, /* inertial measurement unit      */
	REMAPPR_CAP_RGB           = 1u << 11, /* addressable RGB LEDs           */
	REMAPPR_CAP_LEDS          = 1u << 12, /* simple status LEDs             */
	REMAPPR_CAP_DISPLAY       = 1u << 13, /* OLED / display                 */
	REMAPPR_CAP_HAPTIC        = 1u << 14, /* haptic actuator                */
	REMAPPR_CAP_BATTERY       = 1u << 15, /* battery / fuel gauge           */
	REMAPPR_CAP_FLASH_STORAGE = 1u << 16, /* non-volatile config storage    */
	REMAPPR_CAP_ANALOG_AXES   = 1u << 17, /* sticks / triggers / throttle   */
	REMAPPR_CAP_POWER_OFF     = 1u << 18, /* powers off, an input wakes it  */
	REMAPPR_CAP_HID_GAMEPAD   = 1u << 24, /* gamepad / joystick HID iface   */
};

/** A board's full capability set. */
struct remappr_capabilities {
	uint32_t bits;
};

/** True iff @p caps has every bit in @p mask set. */
static inline bool remappr_caps_has(const struct remappr_capabilities *caps, uint32_t mask)
{
	return (caps->bits & mask) == mask;
}

/** Set the capability bits in @p mask. */
static inline void remappr_caps_set(struct remappr_capabilities *caps, uint32_t mask)
{
	caps->bits |= mask;
}

/** Clear the capability bits in @p mask. */
static inline void remappr_caps_clear(struct remappr_capabilities *caps, uint32_t mask)
{
	caps->bits &= ~mask;
}

/** True iff @p board provides every capability @p required asks for. */
bool remappr_caps_satisfies(const struct remappr_capabilities *board,
			    const struct remappr_capabilities *required);

/** The capability bits @p required asks for that @p board lacks (0 = none). */
uint32_t remappr_caps_missing(const struct remappr_capabilities *board,
			      const struct remappr_capabilities *required);

/**
 * Caps-aware blob validation (§4 + §21 gate). Runs the standard structural
 * validation (remappr_blob_validate), then checks that every hardware-demanding
 * table the blob carries is backed by a capability in @p board. Compiled only
 * when CONFIG_REMAPPR_CONFIG_BLOB is set.
 *
 * The structural codec is unchanged; this is an additive, stricter gate.
 *
 * @return REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_CAPABILITY if the board lacks a
 *         demanded capability, or any negative remappr_config_result from the
 *         underlying structural validation.
 */
int remappr_caps_validate_blob(const uint8_t *buf, size_t len,
			       const struct remappr_capabilities *board,
			       struct remappr_blob_header *out_header);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CAPABILITIES_H_ */
