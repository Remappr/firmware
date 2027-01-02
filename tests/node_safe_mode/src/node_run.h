/*
 * The node under test (app/remappr/src/node, with the function the scenario
 * picks): its real main() in a thread, over a stubbed USB, one retained boot
 * counter and one config store. A reset ends the thread and puts the uptime back
 * to 0; retained RAM, flash and static state stay.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef NODE_RUN_H_
#define NODE_RUN_H_

#include <stddef.h>
#include <stdint.h>

#include "blob_builder.h" /* from tests/config_blob/src (see CMakeLists) */

/* A reset well before the boot is marked good, and one well after. */
#define EARLY_MS (CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS / 4)
#define GOOD_MS  (CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS + 1000)

/* The buttons of the last pointer or gamepad report. */
extern uint32_t node_buttons;

/* How often the node's loop has passed. */
extern uint32_t node_passes;

/* The last control reply. */
extern uint8_t node_reply[64];
extern size_t node_reply_len;

/* Reset the node and let it run for @p run_ms. */
void node_boot_for(uint32_t run_ms);

/* Hand the node one control frame, as the host does over USB. */
void node_exchange(const uint8_t *frame, size_t len);

/* One flat control request. @return its status. */
uint8_t node_control(uint8_t cmd, const uint8_t *arg, uint8_t len);

/* End config @p b with @p version, padded as the host pads. */
void node_blob_end(struct bb *b, uint32_t version);

/* Write @p b and commit it. @return the COMMIT's status. */
uint8_t node_push(const struct bb *b);

/* Put @p b in flash, before the node first boots: the config service scans the
 * slots once per image, which a reset here cannot repeat. */
void node_store(const struct bb *b, uint8_t personality);

/* A power cycle: retained RAM is lost. Call node_boot_for() after it. */
void node_power_lost(void);

#endif /* NODE_RUN_H_ */
