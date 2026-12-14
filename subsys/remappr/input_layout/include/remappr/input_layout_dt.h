/*
 * Remappr input layout from the devicetree (docs/plans/input-layout-joystick-plan.md
 * §2): the board's `remappr,input-layout` node as a const table, built at
 * compile time (no RAM).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip one accessor over a build-time table, no abstraction
#ifndef REMAPPR_INPUT_LAYOUT_DT_H_
#define REMAPPR_INPUT_LAYOUT_DT_H_

#include <stdbool.h>

#include <remappr/input_layout.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Fill @p t's form and declared inputs from the board's remappr,input-layout
 * node. The keymap part (key_count, key_geom, key_user) is left as it is, so a
 * keyboard sets its keys and then calls this for any extra inputs.
 *
 * @return true when the board declares the node; false leaves @p t untouched.
 */
bool remappr_input_layout_dt(struct remappr_input_table *t);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_INPUT_LAYOUT_DT_H_ */
