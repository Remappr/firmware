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

/* USB control interface: vendor HID usage pair hosts discover it by (no VID/PID
 * needed), carried by the control interface's report descriptor. */
#define REMAPPR_WIRE_CTRL_USAGE_PAGE    0xFF52U
#define REMAPPR_WIRE_CTRL_USAGE         0x52U

/* Identity block: the control interface's Feature report (no report ID), and the
 * same bytes on every other transport. Layout:
 *   magic[4] | u8 proto_major | u8 proto_minor | u8 fields_len |
 *   fields[fields_len] (each u8 type | u8 len | value[len]) | u16 crc (LE)
 * The CRC is remappr_crc16_ccitt over everything before it. Hosts skip field
 * types they do not know; new fields never need a new major. */
#define REMAPPR_WIRE_ID_MAGIC_0         0x52U /* 'R' */
#define REMAPPR_WIRE_ID_MAGIC_1         0x4DU /* 'M' */
#define REMAPPR_WIRE_ID_MAGIC_2         0x50U /* 'P' */
#define REMAPPR_WIRE_ID_MAGIC_3         0x52U /* 'R' */
#define REMAPPR_WIRE_ID_HDR_LEN         7U
#define REMAPPR_WIRE_ID_CRC_LEN         2U
#define REMAPPR_WIRE_PROTO_MAJOR        REMAPPR_WIRE_UCH_VERSION
#define REMAPPR_WIRE_PROTO_MINOR        0U

/* Identity field types. */
#define REMAPPR_WIRE_ID_PERSONALITY     0x01U /* u8 enum remappr_personality       */
#define REMAPPR_WIRE_ID_FLAGS           0x02U /* bit set, LE, any length            */
#define REMAPPR_WIRE_ID_HW_CAPS         0x03U /* bit set, LE, any length            */
#define REMAPPR_WIRE_ID_UID             0x04U /* device UID bytes                   */
#define REMAPPR_WIRE_ID_CLUSTER         0x05U /* u64 LE cluster id                  */
#define REMAPPR_WIRE_ID_FW_VERSION      0x06U /* u8 major, minor, patch, tweak      */
#define REMAPPR_WIRE_ID_BOARD           0x07U /* board id bytes                     */
#define REMAPPR_WIRE_ID_CONFIG_VERSION  0x08U /* u32 LE active config_version       */
/* One per node a relaying device reaches, repeated: a dongle's bonded nodes and
 * their cluster members, a coordinator's members.
 * uid[8] | u8 personality | u8 state (REMAPPR_WIRE_IDN_* bits) | u16 LE
 * short_id (the relay address: LIST_NODES short-id for a dongle node, the
 * cluster short-id for a member). Readers take the 10-byte form too: it is
 * what the first dongle images send. */
#define REMAPPR_WIRE_ID_NODE            0x09U
#define REMAPPR_WIRE_ID_NODE_LEN        12U

/* Node state bits (REMAPPR_WIRE_ID_NODE). */
#define REMAPPR_WIRE_IDN_ONLINE         0U    /* heard on the radio now              */
#define REMAPPR_WIRE_IDN_SECURED        1U    /* online with its secure session up    */
#define REMAPPR_WIRE_IDN_MEMBER         2U    /* via a coordinator's CLUSTER.RELAY   */

/* Identity flag bits (REMAPPR_WIRE_ID_FLAGS). */
#define REMAPPR_WIRE_IDF_AUTH_REQUIRED  0U
#define REMAPPR_WIRE_IDF_CONFIG_LOCKED  1U
#define REMAPPR_WIRE_IDF_BOOTLOADER     2U
#define REMAPPR_WIRE_IDF_SAFE_MODE      3U
#define REMAPPR_WIRE_IDF_FACTORY_CONFIG 4U
#define REMAPPR_WIRE_IDF_LINK_BUSY      5U
#define REMAPPR_WIRE_IDF_COORDINATOR    6U
#define REMAPPR_WIRE_IDF_RELAYS         7U
#define REMAPPR_WIRE_IDF_DEV_USB_IDS    8U

#endif /* REMAPPR_WIRE_CONSTANTS_H_ */
