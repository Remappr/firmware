/*
 * Remappr control core — the HOST namespace (display part design §4), private
 * to subsys/remappr/control: control.c routes a HOST inner frame here.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip private one-function header mirroring control_sensor.h

#ifndef REMAPPR_CONTROL_HOST_H_
#define REMAPPR_CONTROL_HOST_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/control.h>

/**
 * Dispatch one HOST-namespace inner frame ([cmd | seq | u16 arg_len | arg])
 * into @p resp. @p sealed marks an authorized envelope: the mutating verbs
 * report ERR_AUTH on the plaintext path while auth is wired. @return the reply
 * length, 0 when the request or the buffer cannot hold a header.
 */
size_t remappr_control_host_dispatch(struct remappr_control *c, const uint8_t *req,
				     size_t req_len, uint8_t *resp, size_t resp_cap, bool sealed);

#endif /* REMAPPR_CONTROL_HOST_H_ */
