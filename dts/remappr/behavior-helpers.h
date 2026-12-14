/*
 * Remappr keymap-dsl composite helpers (keymap-dsl §5.5): one line per
 * &macro_ / &type_ / &multitap_ / &modswap_ node instead of a hand-written
 * block. Each helper is a whole root-node fragment, so it goes at the top level
 * of an overlay (outside any `/ { ... };`):
 *
 *   REMAPPR_MACRO(macro_copy, &mpress RK_LCTRL, &mtap RK_C, &mrelease RK_LCTRL)
 *   REMAPPR_TEXT(type_hi, "hi there")
 *   REMAPPR_MULTITAP(multitap_cx, 200, &key RK_C, &key RK_X)
 *   REMAPPR_MODSWAP(modswap_dot, RK_LSHIFT, &key RK_DOT, &key RK_COMMA)
 *
 * Steps are comma-separated, one <...> group each (a group may hold several
 * steps: `&key RK_H &key RK_I`). The expansion is exactly the hand-written node
 * (dts/bindings/remappr,macro.yaml, remappr,type.yaml, remappr,multitap.yaml,
 * remappr,modswap.yaml), so the devicetree output does not change.
 *
 * Included by behavior-tokens.dtsi. SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BEHAVIOR_HELPERS_H_
#define REMAPPR_BEHAVIOR_HELPERS_H_

#include <dt-bindings/remappr/behavior.h>
#include <zephyr/sys/util_macro.h> /* FOR_EACH */

/* Parameter names end in `_` so they never replace a property name. `#` is
 * the stringize operator inside a function-like macro, so the cells property
 * comes from an object-like macro. */
#define REMAPPR_HELPER_CELLS_ #action-cells
#define REMAPPR_HELPER_STEP_(step_) <step_>
#define REMAPPR_HELPER_STEPS_(...) FOR_EACH(REMAPPR_HELPER_STEP_, (,), __VA_ARGS__)

/* A macro (RBH_MACRO): plays the steps in order on press. */
#define REMAPPR_MACRO(name_, ...)                                              \
	/ {                                                                    \
		name_: name_ {                                                 \
			compatible = "remappr,macro";                          \
			REMAPPR_HELPER_CELLS_ = <0>;                           \
			bh-type = <RBH_MACRO>;                                 \
			steps = REMAPPR_HELPER_STEPS_(__VA_ARGS__);            \
		};                                                             \
	};

/* A type-string (lowers to RBH_MACRO): types the printable-ASCII literal. */
#define REMAPPR_TEXT(name_, text_)                                             \
	/ {                                                                    \
		name_: name_ {                                                 \
			compatible = "remappr,type";                           \
			REMAPPR_HELPER_CELLS_ = <0>;                           \
			bh-type = <RBH_MACRO>;                                 \
			text = text_;                                          \
		};                                                             \
	};

/* A tap-dance (RBH_TAP_DANCE): N taps within term_ms run step N. */
#define REMAPPR_MULTITAP(name_, term_ms_, ...)                                 \
	/ {                                                                    \
		name_: name_ {                                                 \
			compatible = "remappr,multitap";                       \
			REMAPPR_HELPER_CELLS_ = <0>;                           \
			bh-type = <RBH_TAP_DANCE>;                             \
			term-ms = <term_ms_>;                                  \
			steps = REMAPPR_HELPER_STEPS_(__VA_ARGS__);            \
		};                                                             \
	};

/* A mod-morph (RBH_MOD_MORPH): `swapped` while mods_ are held, else `normal`. */
#define REMAPPR_MODSWAP(name_, mods_, normal_, swapped_)                       \
	/ {                                                                    \
		name_: name_ {                                                 \
			compatible = "remappr,modswap";                        \
			REMAPPR_HELPER_CELLS_ = <0>;                           \
			bh-type = <RBH_MOD_MORPH>;                             \
			mods = <mods_>;                                        \
			normal = <normal_>;                                    \
			swapped = <swapped_>;                                  \
		};                                                             \
	};

#endif /* REMAPPR_BEHAVIOR_HELPERS_H_ */
