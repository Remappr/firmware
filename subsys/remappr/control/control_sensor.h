/*
 * Remappr control core — the SENSOR namespace (sensor-settings plan §3),
 * private to subsys/remappr/control: control.c routes a SENSOR inner frame
 * here.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip private one-function header mirroring control_joystick.h

#ifndef REMAPPR_CONTROL_SENSOR_H_
#define REMAPPR_CONTROL_SENSOR_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/control.h>

/**
 * Dispatch one SENSOR-namespace inner frame ([cmd | seq | u16 arg_len | arg])
 * into @p resp. @p sealed marks an authorized envelope: the mutating verbs
 * report ERR_AUTH on the plaintext path while auth is wired. @return the reply
 * length, 0 when the request or the buffer cannot hold a header.
 */
size_t remappr_control_sensor_dispatch(struct remappr_control *c, const uint8_t *req,
				       size_t req_len, uint8_t *resp, size_t resp_cap,
				       bool sealed);

#endif /* REMAPPR_CONTROL_SENSOR_H_ */
