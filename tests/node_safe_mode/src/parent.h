/*
 * The coordinator of a node that is a cluster member: the far end of an emulated UART
 * of the node's real node bus. It speaks in the frames a coordinator sends, and hands on
 * what the node sends it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef PARENT_H_
#define PARENT_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/node_proto.h>

/* Greet the node and let it join: a coordinator with @p caps (REMAPPR_NODE_CAP_*) and
 * the functions @p functions (REMAPPR_FN_*). Called again, it greets a joined node with
 * another answer. */
void parent_greets(uint32_t caps, uint32_t functions);

/* It says nothing more, and hears nothing. */
void parent_gone(void);

/* The test's: a gamepad report the node sent, and a key, a media key or a pointer
 * record. Called from the system work queue. */
void parent_got_pad(const uint8_t report[REMAPPR_FN_REPORT_GAMEPAD_LEN]);
void parent_got_input(const struct remappr_input_event *ev);

#endif /* PARENT_H_ */
