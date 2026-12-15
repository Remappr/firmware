/*
 * Table limits and operation support: the bodies of the KEYBOARD verbs
 * GET_TABLE_LIMITS (0x47) and GET_OP_SUPPORT (0x48), shared by every node that
 * decodes a config blob (keyboard, mouse, joystick). Wire layout:
 * docs/protocols/universal-request-response-protocol.md §5.3.
 *
 * Both are paged: u8 version | u16 total | u16 start | u16 count, then count
 * records, each led by a u8 length that counts the bytes after it (a reader
 * skips a record it does not know by that length). All little-endian.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_TABLE_LIMITS_H_
#define REMAPPR_TABLE_LIMITS_H_

#include <stddef.h>
#include <stdint.h>

#include <remappr/config_blob.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_TLIM_VERSION  1U
#define REMAPPR_TLIM_HDR_LEN  7U
#define REMAPPR_TLIM_REC_BODY 8U /* bytes after the length byte */

/* Table ids this file names that config_blob.h does not: the global scope and the
 * definition directory (opaque to the firmware; the client codec owns it). */
#define REMAPPR_TLIM_TBL_GLOBAL  0U
#define REMAPPR_TLIM_TBL_DEF_DIR 34U

/** GET_TABLE_LIMITS resource ids (stable). */
enum remappr_tlim_resource {
	REMAPPR_TLIM_RES_PRIMARY   = 0, /* the table's own record capacity        */
	REMAPPR_TLIM_RES_AGGREGATE = 1, /* children of all records together       */
	REMAPPR_TLIM_RES_PER_ITEM  = 2, /* children of one record                 */
	REMAPPR_TLIM_RES_DEPTH     = 3, /* nesting depth                          */
	REMAPPR_TLIM_RES_REC_SLOTS = 4, /* runtime recording slots                */
	REMAPPR_TLIM_RES_REC_LEN   = 5, /* steps one recording holds              */
	REMAPPR_TLIM_RES_LAYERS    = 6, /* momentary layers held at once          */
	REMAPPR_TLIM_RES_VERSION   = 7, /* newest table format version decoded    */
};

enum remappr_tlim_unit {
	REMAPPR_TLIM_UNIT_COUNT = 0,
	REMAPPR_TLIM_UNIT_BYTES = 1,
	REMAPPR_TLIM_UNIT_DEPTH = 2,
};

enum remappr_tlim_kind {
	REMAPPR_TLIM_KIND_POOL       = 0, /* shared by every record of the table */
	REMAPPR_TLIM_KIND_PER_ITEM   = 1,
	REMAPPR_TLIM_KIND_CONSTRAINT = 2,
};

/**
 * One GET_TABLE_LIMITS page from record @p start into @p buf (@p cap bytes), for
 * a node whose decode storage is @p pools. A table is listed when its pool is
 * built (backed, or sized in a check-only pools struct); records come ordered by
 * (table, resource). @p start past the end gives a page with count 0.
 * @return the page length, or -1 when @p cap holds the header but not the one
 * record that is due (or not even the header).
 */
int remappr_table_limits_page(const struct remappr_config_pools *pools,
			      uint16_t start, uint8_t *buf, size_t cap);

/** GET_OP_SUPPORT domain ids. */
enum remappr_op_domain {
	REMAPPR_OP_DOMAIN_PERIPHERAL = 1, /* op = enum remappr_peripheral_kind */
};

#define REMAPPR_OP_FLAG_AVAILABLE (1U << 0)
#define REMAPPR_OP_MISSING_DRIVER (1U << 0)

/**
 * One GET_OP_SUPPORT page from record @p start: every peripheral kind, available
 * when its bit is set in @p periph_kinds (the mask the VALIDATE gate takes).
 * Return value as remappr_table_limits_page().
 */
int remappr_op_support_page(uint32_t periph_kinds, uint16_t start, uint8_t *buf,
			    size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_TABLE_LIMITS_H_ */
