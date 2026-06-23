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

#endif /* DT_BINDINGS_REMAPPR_BEHAVIOR_H_ */
