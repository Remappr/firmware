/*
 * Remappr behavior-type discriminators for the keymap-dsl `actions` (§5.2).
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * RBH_* are the devicetree names of `enum remappr_behavior_type`. Both are
 * generated from behaviors/<name>/behavior.yaml, so they cannot drift. Each
 * action token node carries `bh-type = <RBH_…>`; the firmware uses it directly
 * as remappr_behavior.type.
 */

#ifndef DT_BINDINGS_REMAPPR_BEHAVIOR_H_
#define DT_BINDINGS_REMAPPR_BEHAVIOR_H_

#include <dt-bindings/remappr/behavior_ids.gen.h>

/*
 * DSL-only granular tokens (keymap-dsl §5.2-F/G/I) — sugar that lowers to a
 * canonical REMAPPR_BH_* in keymap_parse (remappr_map_action) with a fixed
 * op/target, so the engine keeps ONE mouse / lighting / system path. These carry
 * NO engine mirror: they live in a reserved high band (>= RBH_DSL_BASE) so they
 * can never collide with a real RBH_* (== enum remappr_behavior_type; asserted
 * in main.c), and they never reach the RMBC blob — the app emits the lowered
 * REMAPPR_BH_* directly.
 */
#define RBH_DSL_BASE     0x80
#define RBH_MOUSE_BTN    0x80 /* &mousebtn BTN    -> MOUSE  op=KEY,    hold=BTN  */
#define RBH_MOUSE_MOVE   0x81 /* &mousemove DIR   -> MOUSE  op=MOVE,   hold=DIR  */
#define RBH_MOUSE_SCROLL 0x82 /* &mousescroll DIR -> MOUSE  op=SCROLL, hold=DIR  */
#define RBH_BACKLIGHT    0x83 /* &backlight ACT   -> LIGHT  tgt=BACKLIGHT        */
#define RBH_LEDMATRIX    0x84 /* &ledmatrix ACT   -> LIGHT  tgt=PER_KEY          */
#define RBH_SOFTOFF      0x85 /* &softoff         -> SYSTEM act=SOFT_OFF         */
#define RBH_EXTPOWER     0x86 /* &extpower        -> SYSTEM act=EXT_POWER_TOGGLE */
#define RBH_CLEARSTORAGE 0x87 /* &cleareeprom     -> SYSTEM act=CLEAR_STORAGE    */
#define RBH_DEBUG        0x88 /* &debug           -> SYSTEM act=DEBUG_TOGGLE     */
#define RBH_NKRO         0x89 /* &nkro            -> SYSTEM act=NKRO_TOGGLE      */
#define RBH_SWAPKEYS     0x8A /* &swapkeys        -> SYSTEM act=SWAP_KEYS        */
#define RBH_DRAGSCROLL   0x8B /* &dragscroll      -> MOUSE  op=DRAGSCROLL        */
/* §5.2-J peripherals (HW-gated): each lowers to PERIPHERAL with a fixed kind. */
#define RBH_ENCODER      0x8C /* &encoder GO       -> PERIPHERAL ENCODER         */
#define RBH_DIPSWITCH    0x8D /* &dipswitch CODE   -> PERIPHERAL DIPSWITCH       */
#define RBH_HAPTIC       0x8E /* &haptic ACT       -> PERIPHERAL HAPTIC          */
#define RBH_AUDIO        0x8F /* &audio ACT        -> PERIPHERAL AUDIO           */
#define RBH_JOYSTICK     0x90 /* &joystick BTN     -> PERIPHERAL JOYSTICK        */
#define RBH_MIDI         0x91 /* &midi CODE        -> PERIPHERAL MIDI            */
#define RBH_STENO        0x92 /* &steno CODE       -> PERIPHERAL STENO           */
#define RBH_SEQUENCER    0x93 /* &sequencer CODE   -> PERIPHERAL SEQUENCER       */
#define RBH_WPM          0x94 /* &wpm              -> PERIPHERAL WPM             */
#define RBH_RAWHID       0x95 /* &rawhid CODE      -> PERIPHERAL RAWHID          */
#define RBH_INDICATOR    0x96 /* &indicator ACT    -> LIGHT  tgt=INDICATOR       */
#define RBH_UNPAIR       0x97 /* &unpair           -> SYSTEM act=UNPAIR (P1)     */

#endif /* DT_BINDINGS_REMAPPR_BEHAVIOR_H_ */
