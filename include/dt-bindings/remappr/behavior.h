/*
 * Remappr behavior-type discriminators for the keymap-dsl `actions` (§5.2).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * RBH_* are the devicetree names of `enum remappr_behavior_type`. Both are
 * generated from behaviors/<name>/behavior.yaml, so they cannot drift. Each
 * action token node carries `bh-type = <RBH_…>`. A real behavior's value is its
 * remappr_behavior.type. An alias (>= RBH_DSL_BASE) is lowered to its target by
 * remappr_map_action, so it never reaches the engine or a blob.
 */

#ifndef DT_BINDINGS_REMAPPR_BEHAVIOR_H_
#define DT_BINDINGS_REMAPPR_BEHAVIOR_H_

#include <dt-bindings/remappr/behavior_ids.gen.h>

#endif /* DT_BINDINGS_REMAPPR_BEHAVIOR_H_ */
