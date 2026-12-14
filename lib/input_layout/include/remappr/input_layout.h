/*
 * Remappr input layout — where every input of a device sits, for the INPUT
 * namespace's GET_INPUT_LAYOUT (docs/plans/input-layout-joystick-plan.md §2).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * One entry per input (a key, a mouse button, a wheel, a stick …): its class,
 * a draw hint, a stable id, the binding position and its rectangle. The pager
 * here packs one GET_INPUT_LAYOUT reply from any source; the table source
 * merges a keyboard's keymap positions with the inputs a board declares in its
 * `remappr,input-layout` devicetree node. Pure C, no kernel: native_sim-tested.
 */
// Pattern check: Strategy (Tier 1) — extended — the ops struct mirrors remappr_control_keymap_ops / mouse_ops in control.h
#ifndef REMAPPR_INPUT_LAYOUT_H_
#define REMAPPR_INPUT_LAYOUT_H_

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** What kind of input an entry is (wire enum, append-only). Not
 *  remappr_ui_kind: its SLIDER/TOUCH values clash with the wire
 *  remappr_input_kind (§2). */
enum remappr_input_class {
	REMAPPR_INPUT_CLASS_KEY     = 0,
	REMAPPR_INPUT_CLASS_BUTTON  = 1,
	REMAPPR_INPUT_CLASS_ENCODER = 2,
	REMAPPR_INPUT_CLASS_WHEEL   = 3,
	REMAPPR_INPUT_CLASS_SENSOR  = 4,
	REMAPPR_INPUT_CLASS_STICK   = 5,
	REMAPPR_INPUT_CLASS_TRIGGER = 6,
	REMAPPR_INPUT_CLASS_HAT     = 7,
	REMAPPR_INPUT_CLASS_AXIS    = 8,
	REMAPPR_INPUT_CLASS_SLIDER  = 9,
	/* An output with a place on the device (a screen): drawn, not bound. */
	REMAPPR_INPUT_CLASS_DISPLAY = 10,
	/* 11..255 reserved (append-only). */
};

/** Draw hint for the app (wire enum, append-only); 0 = the class default. The
 *  values match the app's ControlShape. */
enum remappr_input_shape {
	REMAPPR_INPUT_SHAPE_AUTO         = 0,
	REMAPPR_INPUT_SHAPE_KEY          = 1,
	REMAPPR_INPUT_SHAPE_ROUND        = 2,
	REMAPPR_INPUT_SHAPE_PILL         = 3,
	REMAPPR_INPUT_SHAPE_STICK        = 4,
	REMAPPR_INPUT_SHAPE_DPAD         = 5,
	REMAPPR_INPUT_SHAPE_HAT          = 6,
	REMAPPR_INPUT_SHAPE_TRIGGER      = 7,
	REMAPPR_INPUT_SHAPE_TRIGGER_SIDE = 8,
	REMAPPR_INPUT_SHAPE_WHEEL        = 9,
	REMAPPR_INPUT_SHAPE_RING         = 10,
	REMAPPR_INPUT_SHAPE_KNOB         = 11,
	REMAPPR_INPUT_SHAPE_SENSOR       = 12,
	REMAPPR_INPUT_SHAPE_MOUSE_LEFT   = 13,
	REMAPPR_INPUT_SHAPE_MOUSE_RIGHT  = 14,
	REMAPPR_INPUT_SHAPE_SCREEN       = 15,
};

/** The device's physical form (wire enum, append-only); 0 = derive it from the
 *  personality. The values match the app's DeviceForm. */
enum remappr_input_form {
	REMAPPR_INPUT_FORM_PERSONALITY = 0,
	REMAPPR_INPUT_FORM_KEYBOARD    = 1,
	REMAPPR_INPUT_FORM_MACROPAD    = 2,
	REMAPPR_INPUT_FORM_MOUSE       = 3,
	REMAPPR_INPUT_FORM_GAMEPAD     = 4,
	REMAPPR_INPUT_FORM_FLIGHTSTICK = 5,
};

/** GET_INPUT_LAYOUT reply format version. */
#define REMAPPR_INPUT_LAYOUT_VERSION 1U

/** Reply header: u8 version | u8 form | u16 total | u16 start | u8 count. */
#define REMAPPR_INPUT_LAYOUT_HDR_LEN 7U

/** One entry: u8 class | u8 shape | u16 input_id | u16 position |
 *  u16 x, y, w, h | i16 rot | u16 rotx, roty (LE). */
#define REMAPPR_INPUT_LAYOUT_ENTRY_LEN 20U

/** `position` of an input that is not bound by position. */
#define REMAPPR_INPUT_POSITION_NONE 0xFFFFU

/** `input_id` of an input whose ordinal does not fit the id (> 255 of one
 *  class): the app falls back to its position. */
#define REMAPPR_INPUT_ID_NONE 0xFFFFU

/**
 * One input. Geometry is in 1/100 key-unit, top-left corner; @p rot is in
 * 1/100 degree, clockwise; @p rotx / @p roty are the rotation pivot. Field
 * order == wire order.
 */
struct remappr_input_entry {
	uint8_t  cls;      /* enum remappr_input_class */
	uint8_t  shape;    /* enum remappr_input_shape */
	uint16_t input_id; /* (class << 8) | ordinal within the class */
	uint16_t position; /* binding position, or REMAPPR_INPUT_POSITION_NONE */
	uint16_t x;
	uint16_t y;
	uint16_t w;
	uint16_t h;
	int16_t  rot;
	uint16_t rotx;
	uint16_t roty;
};

/**
 * A layout source. @p count is the number of entries; @p get fills entry
 * @p idx and returns 0, or non-zero when @p idx is out of range. @p form is
 * the device form (enum remappr_input_form). All run on the dispatch thread.
 */
struct remappr_input_layout_ops {
	uint8_t  (*form)(void *user);
	uint16_t (*count)(void *user);
	int      (*get)(void *user, uint16_t idx, struct remappr_input_entry *out);
};

/** The stable id of the @p ordinal-th input of class @p cls, or
 *  REMAPPR_INPUT_ID_NONE when the ordinal does not fit one byte. */
uint16_t remappr_input_id(uint8_t cls, uint16_t ordinal);

/** Write @p e as one 20-byte wire entry at @p out. */
void remappr_input_layout_put_entry(uint8_t *out,
				    const struct remappr_input_entry *e);

/**
 * Pack one GET_INPUT_LAYOUT reply page into @p buf: the header, then as many
 * entries from @p start as fit in @p budget bytes (at most 255).
 *
 * @return 0 and the reply length in @p len; -ENOSPC when @p budget cannot hold
 *         the header, or no entry while some remain; -EIO when @p ops->get
 *         fails for an index below its own count.
 */
int remappr_input_layout_page(const struct remappr_input_layout_ops *ops,
			      void *user, uint16_t start, uint8_t *buf,
			      size_t budget, size_t *len);

/**
 * One declared input of a board (a `remappr,input-layout` child), before its
 * id is known. Same units as struct remappr_input_entry.
 */
struct remappr_input_def {
	uint8_t  cls;
	uint8_t  shape;
	uint16_t position;
	uint16_t x;
	uint16_t y;
	uint16_t w;
	uint16_t h;
	int16_t  rot;
	uint16_t rotx;
	uint16_t roty;
	/* Input code of the key whose position this input takes (an encoder's
	 * push), resolved by the table's code_position; 0 = none. */
	uint16_t press_code;
	/* The part this input is (a slider's device), or NULL. Its ordinal is
	 * then the part's rank in its class (the table's part_ordinal), so the
	 * app's slot and the part the config addresses are one; otherwise it
	 * counts in declaration order. Name every input of a class or none. */
	const void *part;
};

/**
 * A device's layout as a table: @p key_count keymap positions first (class
 * KEY, position == index, geometry from @p key_geom), then the @p def_count
 * declared inputs. Ordinals count per class across both parts, so a declared
 * KEY follows the keymap's.
 */
struct remappr_input_table {
	uint8_t  form;
	uint16_t key_count;
	/* Fill the geometry (and shape) of keymap position @p pos; 0 or non-zero
	 * when out of range. Unused when key_count is 0. */
	int    (*key_geom)(void *user, uint16_t pos, struct remappr_input_def *out);
	void    *key_user;
	/* Position of the key that reports input code @p code, or < 0 when no
	 * key does; resolves a declared input's press_code. NULL = none. */
	int    (*code_position)(void *user, uint16_t code);
	/* Rank of @p part among the parts of its class, or < 0 when it is not a
	 * part; gives a declared input with `part` its ordinal. NULL = none. */
	int    (*part_ordinal)(const void *part);
	const struct remappr_input_def *defs;
	uint16_t def_count;
};

/** Ops over a struct remappr_input_table (the user pointer). */
extern const struct remappr_input_layout_ops remappr_input_table_ops;

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_INPUT_LAYOUT_H_ */
