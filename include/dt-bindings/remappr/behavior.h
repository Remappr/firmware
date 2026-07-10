/*
 * Remappr behavior-type discriminators for the keymap-dsl `actions` (§5.2).
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * RBH_* are devicetree-usable mirrors of `enum remappr_behavior_type`
 * (include/remappr/behavior_table.h) — the ONE behavior vocabulary shared by
 * JSON, devicetree, the RMBC blob and the engine (keymap-dsl §0.5). Each action
 * token node (dts/remappr/behavior-tokens.dtsi) carries `bh-type = <RBH_…>`; the
 * firmware uses it directly as remappr_behavior.type. main.c BUILD_ASSERTs each
 * RBH_* == its REMAPPR_BH_* so the mirror can never silently drift.
 *
 * (A separate name set is required only because devicetree cannot reference a C
 * enumerator; the VALUES are the vocabulary, asserted identical.)
 */

#ifndef DT_BINDINGS_REMAPPR_BEHAVIOR_H_
#define DT_BINDINGS_REMAPPR_BEHAVIOR_H_

#define RBH_NONE         0  /* &block   — opaque no-op, stops fall-through   */
#define RBH_TRANS        1  /* &pass    — transparent, defer to layer below  */
#define RBH_KEY          2  /* &key K                                        */
#define RBH_MOD_TAP      3  /* &modtap MODS K                                */
#define RBH_LAYER_TAP    4  /* &layertap L K                                 */
#define RBH_MOMENTARY    5  /* &momentary L                                  */
#define RBH_TO           6  /* &setbase L                                    */
#define RBH_STICKY_MOD   7  /* &stickymod MODS                               */
#define RBH_STICKY_LAYER 8  /* &stickylayer L                                */
#define RBH_MOD_MORPH    9  /* &modswap_<n> (composite, P2.5)                */
#define RBH_TAP_DANCE    10 /* &multitap_<n> (composite, P2.5)               */
#define RBH_MACRO        11 /* &macro_<n>   (composite, P2.5)                */
#define RBH_TOGGLE_LAYER 12 /* &togglelayer L                                */
#define RBH_KEY_TOGGLE   13 /* &keylock K                                    */
#define RBH_KEY_REPEAT   14 /* &repeat                                       */
#define RBH_CAPS_WORD    15 /* &capsword                                     */
#define RBH_SYSTEM       16 /* &system ACT                                   */
#define RBH_MOUSE        17 /* &mouse … (later phase)                        */
#define RBH_OUTPUT       18 /* &output … (later phase)                       */
#define RBH_LIGHTING     19 /* &light …  (later phase)                       */
#define RBH_AUTO_SHIFT   20 /* &autoshift MODS K                             */
#define RBH_LEADER       21 /* &leader MS                                    */
#define RBH_KEY_MODS     22 /* &mods MODS K                                  */
#define RBH_ALT_REPEAT   23 /* &altrepeat                                    */
#define RBH_LAYER_MOD    24 /* &layermod L MODS                              */
#define RBH_TAP_TOGGLE   25 /* &taptoggle L                                  */
#define RBH_LAYER_LOCK   26 /* &layerlock                                    */
#define RBH_TO_SAVED     27 /* &setbasesaved L                               */
#define RBH_GUI_LOCK     28 /* &guilock ACT                                  */
#define RBH_SECURE       29 /* &secure ACT                                   */
#define RBH_TUNE_TERM    30 /* &tunetapterm MS                               */
#define RBH_UNICODE      31 /* &unicode CP                                   */
#define RBH_AUTOCORRECT  32 /* &autocorrect ACT                              */
#define RBH_AUTO_LAYER   33 /* &autolayer L                                  */
#define RBH_MACRO_RECORD 34 /* &recordmacro N                                */
#define RBH_MACRO_PLAY   35 /* &playmacro N                                  */
#define RBH_PERIPHERAL   36 /* (engine type backing the §5.2-J device verbs) */
#define RBH_CONSUMER     37 /* &consumer RC_*  — Consumer-page media key      */
#define RBH_SYS_CTRL     38 /* &syscontrol RSC_* — GD System Control (power)  */
#define RBH_STICKY_KEY   39 /* &stickykey RK_* — one-shot key (next-key hold) */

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
