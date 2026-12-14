/*
 * Remappr frozen wire constants — the single source of truth for the RUCP
 * (0xE2 / UCH) universal control protocol byte values (universal node system
 * plan §7).
 *
 * These values are on the wire and MUST NOT change without a version bump. They
 * were previously re-declared as literals in several headers that cannot depend
 * on the control core (the pure dongle_hub, the SPI glue), kept in sync by hand
 * — hub_relay.c only static-asserts the role mask, so the RUCP tag/UCH/auth
 * values relied on comments alone. This leaf header (no dependencies, safe to
 * include anywhere) holds them once; control.h and dongle_hub.h alias their
 * domain-named macros to these so there is exactly one literal per value.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip relocating frozen wire literals into one header, no logic

#ifndef REMAPPR_WIRE_CONSTANTS_H_
#define REMAPPR_WIRE_CONSTANTS_H_

/* Layer-0 transport demux tags (byte 0 of a control frame). */
#define REMAPPR_WIRE_UNIVERSAL_TAG      0xE2U /* [0xE2][UCH:8][inner] universal   */
#define REMAPPR_WIRE_SEALED_TAG         0xE1U /* sealed AEAD envelope             */
#define REMAPPR_WIRE_PEER_PIPE_TAG      0xE3U /* ESB peer: node-bus COBS bytes    */

/* UCH (universal control header) layout + flags. */
#define REMAPPR_WIRE_UCH_LEN            8U    /* on-wire size of struct remappr_uch */
#define REMAPPR_WIRE_UCH_VERSION        2U    /* proto-v2 marker; bump on layout change */
#define REMAPPR_WIRE_UCH_REQUEST_ID_NONE 0xFFU /* fire-and-forget: no reply       */

#define REMAPPR_WIRE_UCH_FLAG_RESP      0x01U /* bit0: 1=response, 0=request      */
#define REMAPPR_WIRE_UCH_FLAG_EVENT     0x02U /* bit1: unsolicited subscription   */
#define REMAPPR_WIRE_UCH_FLAG_FRAG_MORE 0x04U /* bit2: more fragments follow      */
#define REMAPPR_WIRE_UCH_FLAG_FRAG_FIRST 0x08U /* bit3: first fragment            */

/* §19 control-auth handshake verbs (inner command ids). */
#define REMAPPR_WIRE_CMD_AUTH_BEGIN     0x60U /* data: 32-byte device pubkey      */
#define REMAPPR_WIRE_CMD_AUTH_FINISH    0x61U /* arg:  32-byte host pubkey        */

#endif /* REMAPPR_WIRE_CONSTANTS_H_ */
