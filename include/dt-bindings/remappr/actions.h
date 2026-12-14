/*
 * Remappr keymap-dsl action VALUES (§5.2) — devicetree-usable mirrors of the C
 * enums in lib/behavior/include/remappr/behavior_table.h (remappr_output_action,
 * remappr_mouse_op/button/dir, remappr_lighting_action/target, remappr_macro_op).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * Like RBH_* (dt-bindings/remappr/behavior.h), these exist only because
 * devicetree cannot reference a C enumerator — the VALUES are the one shared
 * vocabulary across JSON / devicetree / RMBC blob / engine (keymap-dsl §0.5).
 * the keyboard image BUILD_ASSERTs each mirror == its enum so they can never
 * silently drift. No identifiers from other firmware (keymap-dsl §0).
 */

#ifndef DT_BINDINGS_REMAPPR_ACTIONS_H_
#define DT_BINDINGS_REMAPPR_ACTIONS_H_

/* enum remappr_output_action — &output param0 (route / connectivity verb). */
#define RO_USB           0
#define RO_BLE           1
#define RO_TOGGLE        2
#define RO_NONE          3
#define RO_BT_CLEAR      4
#define RO_BT_NEXT       5
#define RO_BT_PREV       6
#define RO_BT_DISCONNECT 7

/* enum remappr_mouse_op — &mouse param0 (operation kind). */
#define RMS_KEY        0  /* param1 = RMB_* button    */
#define RMS_MOVE       1  /* param1 = RMD_* direction */
#define RMS_SCROLL     2  /* param1 = RMD_* direction */
#define RMS_DRAGSCROLL 3  /* &dragscroll: motion -> scroll while held */

/* enum remappr_mouse_button — &mouse param1 when op = RMS_KEY. */
#define RMB_LEFT   0
#define RMB_RIGHT  1
#define RMB_MIDDLE 2
#define RMB_MB4    3
#define RMB_MB5    4

/* enum remappr_mouse_dir — &mouse param1 when op = RMS_MOVE / RMS_SCROLL. */
#define RMD_UP    0
#define RMD_DOWN  1
#define RMD_LEFT  2
#define RMD_RIGHT 3

/* enum remappr_lighting_action — &light param0 (verb). COLOR carries hue/sat/val,
 * SET carries val (level); the rest are bare verbs. */
#define RL_TOGGLE      0
#define RL_ON          1
#define RL_OFF         2
#define RL_BRI_UP      3
#define RL_BRI_DOWN    4
#define RL_HUE_UP      5
#define RL_HUE_DOWN    6
#define RL_SAT_UP      7
#define RL_SAT_DOWN    8
#define RL_EFFECT_NEXT 9
#define RL_EFFECT_PREV 10
#define RL_SPEED_UP    11
#define RL_SPEED_DOWN  12
#define RL_CYCLE       13
#define RL_COLOR       14
#define RL_SET         15

/* enum remappr_lighting_target — &light param1 (which surface). */
#define RLT_UNDERGLOW 0
#define RLT_BACKLIGHT 1
#define RLT_PER_KEY   2
#define RLT_INDICATOR 3 /* lock-state / status LEDs (&indicator) */

/* enum remappr_macro_op — a macro `step`'s op (keymap-dsl §5.5 macro). */
#define RMAC_TAP     0  /* arg = usage: press then release           */
#define RMAC_PRESS   1  /* arg = usage/mod: press and hold           */
#define RMAC_RELEASE 2  /* arg = usage/mod: release                  */
#define RMAC_WAIT    3  /* arg = milliseconds: pause before next step */
#define RMAC_PAUSE   4  /* no arg: pause until the invoking key lifts */
#define RMAC_CALL    5  /* arg = macro index: play that macro inline  */

/* enum remappr_lock_action — &guilock / &secure param0 (state to apply). */
#define RLK_OFF    0
#define RLK_ON     1
#define RLK_TOGGLE 2

#endif /* DT_BINDINGS_REMAPPR_ACTIONS_H_ */
