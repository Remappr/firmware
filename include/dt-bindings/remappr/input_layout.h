/*
 * Remappr input-layout constants for `remappr,input-layout` devicetree nodes
 * (docs/plans/input-layout-joystick-plan.md §2): an input's class, its draw shape
 * and the device form. Values equal the wire enums in <remappr/input_layout.h>
 * (the glue BUILD_ASSERTs it).
 *
 *   input_layout {
 *       compatible = "remappr,input-layout";
 *       form = <INPUT_FORM_MOUSE>;
 *       left {
 *           class = <INPUT_CLASS_BUTTON>;
 *           shape = <INPUT_SHAPE_MOUSE_LEFT>;
 *           rect = <0 0 150 300>;      // x y w h, 1/100 key-unit
 *           position = <0>;
 *       };
 *   };
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip devicetree constant table, no logic

#ifndef DT_BINDINGS_REMAPPR_INPUT_LAYOUT_H_
#define DT_BINDINGS_REMAPPR_INPUT_LAYOUT_H_

#define INPUT_CLASS_KEY     0
#define INPUT_CLASS_BUTTON  1
#define INPUT_CLASS_ENCODER 2
#define INPUT_CLASS_WHEEL   3
#define INPUT_CLASS_SENSOR  4
#define INPUT_CLASS_STICK   5
#define INPUT_CLASS_TRIGGER 6
#define INPUT_CLASS_HAT     7
#define INPUT_CLASS_AXIS    8
#define INPUT_CLASS_SLIDER  9
#define INPUT_CLASS_DISPLAY 10

#define INPUT_SHAPE_AUTO         0
#define INPUT_SHAPE_KEY          1
#define INPUT_SHAPE_ROUND        2
#define INPUT_SHAPE_PILL         3
#define INPUT_SHAPE_STICK        4
#define INPUT_SHAPE_DPAD         5
#define INPUT_SHAPE_HAT          6
#define INPUT_SHAPE_TRIGGER      7
#define INPUT_SHAPE_TRIGGER_SIDE 8
#define INPUT_SHAPE_WHEEL        9
#define INPUT_SHAPE_RING         10
#define INPUT_SHAPE_KNOB         11
#define INPUT_SHAPE_SENSOR       12
#define INPUT_SHAPE_MOUSE_LEFT   13
#define INPUT_SHAPE_MOUSE_RIGHT  14
#define INPUT_SHAPE_SCREEN       15

#define INPUT_FORM_PERSONALITY 0
#define INPUT_FORM_KEYBOARD    1
#define INPUT_FORM_MACROPAD    2
#define INPUT_FORM_MOUSE       3
#define INPUT_FORM_GAMEPAD     4
#define INPUT_FORM_FLIGHTSTICK 5

/* `position` of an input that is not bound by position (the default). */
#define INPUT_POSITION_NONE 0xFFFF

#endif /* DT_BINDINGS_REMAPPR_INPUT_LAYOUT_H_ */
