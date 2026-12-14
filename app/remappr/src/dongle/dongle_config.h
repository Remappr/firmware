/*
 * Remappr dongle — settings a pushed config can change (TBL_DONGLE), with the
 * image's Kconfig values as defaults. Internal to the dongle image (app/remappr/src/dongle).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_DONGLE_CONFIG_H_
#define REMAPPR_APP_DONGLE_CONFIG_H_

#include <stdint.h>

/** Load the stored config through the device-config service and apply it (or
 *  the defaults). Call once the hub is up: it sets the hub's failsafe. */
int dongle_config_init(void);

/** Pairing window length currently in force, ms. */
uint32_t dongle_config_pair_window_ms(void);

/** PAIR_DONE replay grace currently in force, ms. */
uint32_t dongle_config_pair_done_replay_ms(void);

#endif /* REMAPPR_APP_DONGLE_CONFIG_H_ */
