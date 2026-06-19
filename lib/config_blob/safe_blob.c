/*
 * Remappr compiled-in recovery (safe) config blob — see safe_blob.h.
 *
 * Emits the little-endian RMBC wire layout (lib/config_blob: 20-byte header +
 * length-prefixed tables) for a minimal single-layer recovery keymap, built
 * once into a static buffer. Mirrors the seed_config.c encoder pattern, but the
 * decoded result is a usable keymap (LAYER + BEHAVIOR + BINDING) — the engine
 * can actually drive keys from it — not just a structurally valid stub.
 *
 * The four recovery cells: two letter keys (so a user can confirm the device
 * responds), Escape, and a BOOTLOADER system key (jump to DFU for re-flash).
 * The blob declares no personality table — the safe-mode boot path forces the
 * RECOVERY personality directly — and no optional tables, so it is always within
 * budget and capability-free on any board.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/safe_blob.h>

#include <remappr/config_blob.h>
#include <remappr/behavior_table.h>

#include <string.h>

/* HID keyboard/keypad usages for the recovery cells. */
#define HID_A   0x04U
#define HID_B   0x05U
#define HID_ESC 0x29U

#define LAYER_PAYLOAD_LEN    8U  /* num_layers,num_positions,term,debounce (u16×4) */
#define BEHAVIOR_RECORD_LEN  16U
#define BEHAVIOR_PAYLOAD_LEN (2U + REMAPPR_SAFE_BLOB_NUM_BEHAVIORS * BEHAVIOR_RECORD_LEN)
#define BINDING_PAYLOAD_LEN \
	(REMAPPR_SAFE_BLOB_NUM_LAYERS * REMAPPR_SAFE_BLOB_NUM_POSITIONS * 2U)

#define BODY_LEN                                                                \
	((REMAPPR_BLOB_TABLE_HDR_LEN + LAYER_PAYLOAD_LEN) +                     \
	 (REMAPPR_BLOB_TABLE_HDR_LEN + BEHAVIOR_PAYLOAD_LEN) +                  \
	 (REMAPPR_BLOB_TABLE_HDR_LEN + BINDING_PAYLOAD_LEN))

#define SAFE_BLOB_LEN (REMAPPR_BLOB_HEADER_LEN + BODY_LEN)

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
	p[2] = (uint8_t)((v >> 16) & 0xFFU);
	p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* Emit a length-prefixed table header (u16 id, u16 version, u32 payload len)
 * and return the offset just past it. */
static uint32_t put_table_hdr(uint8_t *body, uint32_t off, uint16_t id,
			      uint32_t payload_len)
{
	put16(&body[off], id);            off += 2U;
	put16(&body[off], 1U);            off += 2U; /* table version 1 */
	put32(&body[off], payload_len);   off += 4U;
	return off;
}

/* Emit one 16-byte BEHAVIOR record of @p type with usage/action in `tap`; all
 * other fields zero (KEY emits `tap`, SYSTEM fires action `tap`). */
static uint32_t put_behavior(uint8_t *body, uint32_t off, uint8_t type,
			     uint16_t tap)
{
	memset(&body[off], 0, BEHAVIOR_RECORD_LEN);
	body[off + 0U] = type;            /* type            */
	put16(&body[off + 4U], tap);      /* tap (usage/action) */
	return off + BEHAVIOR_RECORD_LEN;
}

static void build(uint8_t *buf)
{
	uint8_t *body = &buf[REMAPPR_BLOB_HEADER_LEN];
	uint32_t off = 0U;

	/* LAYER: one layer, four positions, default timing. */
	off = put_table_hdr(body, off, REMAPPR_TBL_LAYER, LAYER_PAYLOAD_LEN);
	put16(&body[off], REMAPPR_SAFE_BLOB_NUM_LAYERS);    off += 2U;
	put16(&body[off], REMAPPR_SAFE_BLOB_NUM_POSITIONS); off += 2U;
	put16(&body[off], 200U);                            off += 2U; /* term_ms */
	put16(&body[off], 5U);                              off += 2U; /* debounce_ms */

	/* BEHAVIOR: the four recovery cells. */
	off = put_table_hdr(body, off, REMAPPR_TBL_BEHAVIOR, BEHAVIOR_PAYLOAD_LEN);
	put16(&body[off], REMAPPR_SAFE_BLOB_NUM_BEHAVIORS); off += 2U;
	off = put_behavior(body, off, REMAPPR_BH_KEY, HID_A);
	off = put_behavior(body, off, REMAPPR_BH_KEY, HID_B);
	off = put_behavior(body, off, REMAPPR_BH_KEY, HID_ESC);
	off = put_behavior(body, off, REMAPPR_BH_SYSTEM, REMAPPR_SYS_BOOTLOADER);

	/* BINDING: one behavior index per cell, layer-major (cells 0..3 -> bh 0..3). */
	off = put_table_hdr(body, off, REMAPPR_TBL_BINDING, BINDING_PAYLOAD_LEN);
	for (uint16_t i = 0; i < REMAPPR_SAFE_BLOB_NUM_LAYERS *
				    REMAPPR_SAFE_BLOB_NUM_POSITIONS; i++) {
		put16(&body[off], i); off += 2U;
	}

	/* Header: magic, schema_version, min_reader_version, config_version=0
	 * (never compared against a stored slot), body_len, crc32(body). */
	put32(&buf[0], REMAPPR_BLOB_MAGIC);
	put16(&buf[4], 1U);
	put16(&buf[6], REMAPPR_BLOB_READER_VERSION);
	put32(&buf[8], 0U);
	put32(&buf[12], off);
	put32(&buf[16], remappr_crc32(body, off));
}

const uint8_t *remappr_safe_blob(size_t *len)
{
	static uint8_t blob[SAFE_BLOB_LEN];
	static bool built;

	if (!built) {
		build(blob);
		built = true;
	}
	if (len != NULL) {
		*len = sizeof(blob);
	}
	return blob;
}
