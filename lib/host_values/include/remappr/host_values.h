// Pattern check: no GoF pattern (-) — rejected — a fixed-slot store with injected time; plain functions over one struct.
/*
 * Remappr host values (display part design §4): values the computer pushes
 * while its app is connected (time, CPU, media, text), which the device shows
 * by itself (sync by state, not pixels). Each value expires when the host
 * stops refreshing it, so a closed app leaves "--", not a stale number.
 *
 * HOST namespace 0x0B (ns_version 1):
 *   0x01 GET_HOST_KEYS      -> u8 ver(=1), u8 n, n x u8 key: the keys the
 *                              stored screens show (the host pushes only those)
 *   0x02 SET_HOST_VALUE     (sealed) u8 key, u8 type, u8 off, u8 total,
 *                              data (<= REMAPPR_HOST_DATA_MAX)
 *   0x03 CLEAR_HOST_VALUES  (sealed) no arg
 *
 * Types: INT (data = i32), TIME (data = u32 local seconds since 1970; the
 * device keeps it ticking), TEXT (bytes off..off+len of a total-byte string;
 * the value changes once every byte of it has arrived).
 *
 * The store below is pure C with the time passed in (unit-tested); the
 * service around it is subsys/remappr/host_values.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HOST_VALUES_H_
#define REMAPPR_HOST_VALUES_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_HOST_NS_VERSION 1U

enum remappr_host_verb {
	REMAPPR_HOST_GET_KEYS  = 0x01,
	REMAPPR_HOST_SET_VALUE = 0x02,
	REMAPPR_HOST_CLEAR     = 0x03,
};

#define REMAPPR_HOST_SET_HDR_LEN 4U  /* key | type | off | total */
#define REMAPPR_HOST_DATA_MAX    20U /* bytes of data in one SET */
#define REMAPPR_HOST_TEXT_MAX    64U /* longest TEXT value       */
#define REMAPPR_HOST_KEY_MAX     0x3FU

/** Value types (append-only, wire). */
enum remappr_host_type {
	REMAPPR_HOST_INT  = 0,
	REMAPPR_HOST_TEXT = 1,
	REMAPPR_HOST_TIME = 2,
};

/** Keys (registry, append-only, wire); 0x10-0x1F are the user's own text. */
#define REMAPPR_HOST_KEY_TIME         0x01 /* TIME                     */
#define REMAPPR_HOST_KEY_CPU          0x02 /* INT %                    */
#define REMAPPR_HOST_KEY_RAM          0x03 /* INT %                    */
#define REMAPPR_HOST_KEY_MEDIA_TITLE  0x04 /* TEXT                     */
#define REMAPPR_HOST_KEY_MEDIA_ARTIST 0x05 /* TEXT                     */
#define REMAPPR_HOST_KEY_VOLUME       0x06 /* INT %                    */
#define REMAPPR_HOST_KEY_NOTIFICATION 0x07 /* TEXT                     */
#define REMAPPR_HOST_KEY_USER_FIRST   0x10 /* TEXT, user slot 0        */
#define REMAPPR_HOST_KEY_USER_LAST    0x1F /* TEXT, user slot 15       */

#ifndef REMAPPR_HOST_SLOTS
#define REMAPPR_HOST_SLOTS 16U
#endif

/** A TIME value lives this long without a refresh (the device ticks it). */
#define REMAPPR_HOST_TIME_TTL_MS (24U * 3600U * 1000U)

struct remappr_host_slot {
	bool used;
	uint8_t key;
	uint8_t type;
	uint8_t len; /* TEXT bytes */
	int32_t num; /* INT / TIME */
	uint32_t set_ms;
	char text[REMAPPR_HOST_TEXT_MAX];
};

struct remappr_host_store {
	struct remappr_host_slot slots[REMAPPR_HOST_SLOTS];
	uint32_t ttl_ms; /* INT / TEXT lifetime without a refresh */
	/* The TEXT value arriving in pieces (one at a time). */
	uint8_t stage_key;
	uint8_t stage_total;
	uint8_t stage_got;
	char stage[REMAPPR_HOST_TEXT_MAX];
};

/** A value as read back. */
struct remappr_host_value {
	uint8_t type;
	int32_t num;
	uint8_t len;
	const char *text;
};

/** Empty store; INT / TEXT values live @p ttl_ms without a refresh. */
void remappr_host_store_init(struct remappr_host_store *st, uint32_t ttl_ms);

/**
 * One SET_HOST_VALUE at time @p now_ms. @return 1 when a value changed, 0
 * when a TEXT piece is held until the rest arrives, -EINVAL for a bad key,
 * type, length or piece, -ENOSPC when every slot holds another key.
 */
int remappr_host_store_set(struct remappr_host_store *st, uint8_t key, uint8_t type, uint8_t off,
			   uint8_t total, const uint8_t *data, size_t len, uint32_t now_ms);

/** Value @p key at @p now_ms (a TIME read ticks on from its set time).
 *  @return 0, or -ENODATA when absent or expired. */
int remappr_host_store_get(const struct remappr_host_store *st, uint8_t key, uint32_t now_ms,
			   struct remappr_host_value *out);

/** Forget every value. */
void remappr_host_store_clear(struct remappr_host_store *st);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HOST_VALUES_H_ */
