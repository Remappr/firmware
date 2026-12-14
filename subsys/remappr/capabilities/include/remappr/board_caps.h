/*
 * Remappr board capabilities accessor (§4) — the devicetree-backed board caps.
 *
 * Implemented by subsys/remappr/capabilities (the glue tier) from the board's
 * `remappr,capabilities` node plus inferred devicetree facts. Pure consumers
 * use the model in <remappr/capabilities.h>; this header is the one place that
 * ties a running image to its physical board.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BOARD_CAPS_H_
#define REMAPPR_BOARD_CAPS_H_

#include <remappr/capabilities.h>

#ifdef __cplusplus
extern "C" {
#endif

/** This board's capability set, resolved once from devicetree at link time. */
const struct remappr_capabilities *remappr_board_caps(void);

/**
 * The capability bits this image reports to the host (GET_PERSONALITY_MAP
 * hw_caps): remappr_board_caps() plus the hardware the build turns on (USB HID,
 * BLE, the 2.4 GHz radio, RGB, haptics, a display, flash config storage).
 */
uint32_t remappr_caps_runtime(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BOARD_CAPS_H_ */
