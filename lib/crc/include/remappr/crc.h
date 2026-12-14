/*
 * Remappr shared CRC-8 / CRC-16 (CCITT) — the single source of truth for the
 * frame check used by every Remappr wire format. The output is bit-compatible
 * with Zephyr's crc8_ccitt()/crc16_ccitt() (subsys/crc) so a frame CRC'd by
 * this pure-C lib and one CRC'd by an on-target Zephyr build agree on the wire.
 *
 * Kernel-free (only <stdint.h>/<stddef.h>) so the pure-C library unit tests,
 * which build these translation units without the Zephyr kernel, still compile.
 * Shared by lib/node_proto (USART cluster bus) and lib/spi_link (split-tier SPI
 * link) — neither pulls in the other just to compute a CRC.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CRC_H_
#define REMAPPR_CRC_H_

#include <stddef.h>
#include <stdint.h>

/** CRC-8/CCITT seed — matches Zephyr CRC8_CCITT_INITIAL_VALUE. */
#define REMAPPR_CRC8_SEED  0xFFU
/** CRC-16/CCITT (Kermit) seed — matches a Zephyr crc16_ccitt(0, ...) call. */
#define REMAPPR_CRC16_SEED 0x0000U

/** CRC-8/CCITT (poly 0x07), seed REMAPPR_CRC8_SEED. */
uint8_t remappr_crc8_ccitt(const uint8_t *data, size_t len);

/** CRC-16/CCITT (Kermit), seed REMAPPR_CRC16_SEED. */
uint16_t remappr_crc16_ccitt(const uint8_t *data, size_t len);

#endif /* REMAPPR_CRC_H_ */
