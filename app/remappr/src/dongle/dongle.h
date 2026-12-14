/*
 * Remappr dongle app glue (M7.3b) — wires lib/dongle_hub to ESB and the
 * composite USB HID device on the nRF52840 dongle.
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_DONGLE_DONGLE_H_
#define REMAPPR_APP_DONGLE_DONGLE_H_

/** Bring up USB + bonds + hub + radio and run the receiver loop (no return
 *  on success). @return negative errno on bring-up failure. */
int remappr_dongle_run(void);

#endif /* REMAPPR_APP_DONGLE_DONGLE_H_ */
