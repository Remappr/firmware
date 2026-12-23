/*
 * The node's one pointer report (mouse.c), for what else moves the pointer of a node
 * that is a keyboard too: its mouse keys and its cluster members (kb_pointer.c). The
 * ball, the native buttons, the bindings and the members share one accumulator, so
 * the buttons one of them holds go out with the motion of another, and each release
 * clears only its own hold. Loop thread only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_MOUSE_POINTER_H_
#define REMAPPR_MOUSE_POINTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/mouse.h>

/** The report being gathered. Add motion to it; its buttons change only through the
 *  calls below. */
extern struct remappr_mouse_acc mouse_acc;

/** Send it if it changed, now or at the next slot of the report rate. */
void mouse_flush(void);

/** One binding's edge on button @p idx. The caller flushes. */
void mouse_binding_button(uint8_t idx, bool pressed);

/** The buttons the cluster's members hold, all of them. The caller flushes. */
void mouse_members_hold(uint8_t buttons);

#endif /* REMAPPR_MOUSE_POINTER_H_ */
