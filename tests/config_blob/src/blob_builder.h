/*
 * Test-only blob encoder: assembles a config blob in memory so the decoder and
 * validator can be exercised without the (not-yet-built) TypeScript compiler.
 * Mirrors the wire layout documented in lib/config_blob/keymap_decode.c.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_TEST_BLOB_BUILDER_H_
#define REMAPPR_TEST_BLOB_BUILDER_H_

#include <remappr/config_blob.h>
#include <remappr/link_profile.h>
#include <string.h>

#define BB_CAP 4096

struct bb {
	uint8_t  buf[BB_CAP];
	uint32_t len;       /* bytes written so far (header + body)        */
	uint32_t tlen_off;  /* offset of the open table's length field      */
};

static inline void bb_put8(struct bb *b, uint8_t v)
{
	b->buf[b->len++] = v;
}

static inline void bb_put16(struct bb *b, uint16_t v)
{
	bb_put8(b, (uint8_t)(v & 0xFF));
	bb_put8(b, (uint8_t)(v >> 8));
}

static inline void bb_put32(struct bb *b, uint32_t v)
{
	bb_put16(b, (uint16_t)(v & 0xFFFF));
	bb_put16(b, (uint16_t)(v >> 16));
}

static inline void bb_patch32(struct bb *b, uint32_t off, uint32_t v)
{
	b->buf[off]     = (uint8_t)(v & 0xFF);
	b->buf[off + 1] = (uint8_t)((v >> 8) & 0xFF);
	b->buf[off + 2] = (uint8_t)((v >> 16) & 0xFF);
	b->buf[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}

/* Reserve the 20-byte header; body follows. */
static inline void bb_init(struct bb *b)
{
	memset(b, 0, sizeof(*b));
	b->len = REMAPPR_BLOB_HEADER_LEN;
}

static inline void bb_table_begin(struct bb *b, uint16_t id, uint16_t ver)
{
	bb_put16(b, id);
	bb_put16(b, ver);
	b->tlen_off = b->len;
	bb_put32(b, 0); /* patched in bb_table_end */
}

static inline void bb_table_end(struct bb *b)
{
	uint32_t plen = b->len - (b->tlen_off + 4U);

	bb_patch32(b, b->tlen_off, plen);
}

/* Write the header (magic, versions, body_len, CRC32 of the body). */
static inline void bb_finalize(struct bb *b, uint16_t schema_ver,
			       uint16_t min_reader, uint32_t config_ver)
{
	uint32_t body_len = b->len - REMAPPR_BLOB_HEADER_LEN;

	bb_patch32(b, 0, REMAPPR_BLOB_MAGIC);
	b->buf[4] = (uint8_t)(schema_ver & 0xFF);
	b->buf[5] = (uint8_t)(schema_ver >> 8);
	b->buf[6] = (uint8_t)(min_reader & 0xFF);
	b->buf[7] = (uint8_t)(min_reader >> 8);
	bb_patch32(b, 8, config_ver);
	bb_patch32(b, 12, body_len);
	bb_patch32(b, 16, remappr_crc32(&b->buf[REMAPPR_BLOB_HEADER_LEN], body_len));
}

/* ---- table payload helpers ----------------------------------------------- */

/* LAYER table: dimensions + global defaults (§20 "defaults" block). */
static inline void bb_layer(struct bb *b, uint16_t num_layers,
			    uint16_t num_positions, uint16_t default_term_ms,
			    uint16_t release_debounce_ms)
{
	bb_table_begin(b, REMAPPR_TBL_LAYER, 1);
	bb_put16(b, num_layers);
	bb_put16(b, num_positions);
	bb_put16(b, default_term_ms);
	bb_put16(b, release_debounce_ms);
	bb_table_end(b);
}

/* LAYER table with the optional timing tail (§20: engine eager-press debounce
 * + matrix scan debounce pair; dlen 14 instead of the legacy 8). */
static inline void bb_layer_ext(struct bb *b, uint16_t num_layers,
				uint16_t num_positions, uint16_t default_term_ms,
				uint16_t release_debounce_ms,
				uint16_t press_debounce_ms,
				uint16_t matrix_press_ms, uint16_t matrix_release_ms)
{
	bb_table_begin(b, REMAPPR_TBL_LAYER, 1);
	bb_put16(b, num_layers);
	bb_put16(b, num_positions);
	bb_put16(b, default_term_ms);
	bb_put16(b, release_debounce_ms);
	bb_put16(b, press_debounce_ms);
	bb_put16(b, matrix_press_ms);
	bb_put16(b, matrix_release_ms);
	bb_table_end(b);
}

/* One 16-byte record with explicit composite fields (sub_count, sub_index). */
static inline void bb_behavior_ex(struct bb *b, uint8_t type, uint8_t flavor,
				  uint8_t flags, uint16_t tap, uint16_t hold,
				  uint16_t term, uint16_t quick, uint16_t prior,
				  uint16_t sub_index, uint8_t sub_count)
{
	bb_put8(b, type);
	bb_put8(b, flavor);
	bb_put8(b, flags);
	bb_put8(b, sub_count);
	bb_put16(b, tap);
	bb_put16(b, hold);
	bb_put16(b, term);
	bb_put16(b, quick);
	bb_put16(b, prior);
	bb_put16(b, sub_index);
}

/* One 16-byte BEHAVIOR record (non-composite: sub_index/sub_count = 0). */
static inline void bb_behavior(struct bb *b, uint8_t type, uint8_t flavor,
			       uint8_t flags, uint16_t tap, uint16_t hold,
			       uint16_t term, uint16_t quick, uint16_t prior)
{
	bb_behavior_ex(b, type, flavor, flags, tap, hold, term, quick, prior,
		       0, 0);
}

static inline uint32_t bb_behaviors_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_BEHAVIOR, 1);
	bb_put16(b, count);
	return b->len;
}

static inline void bb_behaviors_end(struct bb *b)
{
	bb_table_end(b);
}

/* SUBS table: identical record framing to BEHAVIOR (§43.3 composite subs). */
static inline void bb_subs_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_SUBS, 1);
	bb_put16(b, count);
}

static inline void bb_subs_end(struct bb *b)
{
	bb_table_end(b);
}

/* BINDING table: num_cells behavior indices, layer-major. */
static inline void bb_bindings(struct bb *b, const uint16_t *idx, uint32_t n)
{
	bb_table_begin(b, REMAPPR_TBL_BINDING, 1);
	for (uint32_t i = 0; i < n; i++) {
		bb_put16(b, idx[i]);
	}
	bb_table_end(b);
}

/* COMBO table: bb_combos_begin, then bb_combo per entry, then bb_combos_end. */
static inline void bb_combos_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_COMBO, 1);
	bb_put16(b, count);
}

static inline void bb_combo(struct bb *b, const uint16_t *positions,
			    uint16_t num_positions, uint16_t timeout_ms,
			    uint8_t layer, uint16_t out_behavior_idx)
{
	bb_put16(b, num_positions);
	bb_put16(b, timeout_ms);
	bb_put8(b, layer);
	bb_put8(b, 0); /* pad */
	bb_put16(b, out_behavior_idx);
	for (uint16_t i = 0; i < num_positions; i++) {
		bb_put16(b, positions[i]);
	}
}

static inline void bb_combos_end(struct bb *b)
{
	bb_table_end(b);
}

/* MACRO table (§43.5): bb_macros_begin(count), then per macro a
 * bb_macro_begin(num_steps) followed by num_steps × bb_macro_step, then
 * bb_macros_end. Step layout: u8 op, u8 pad, u16 arg. */
static inline void bb_macros_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_MACRO, 1);
	bb_put16(b, count);
}

static inline void bb_macro_begin(struct bb *b, uint16_t num_steps)
{
	bb_put16(b, num_steps);
}

static inline void bb_macro_step(struct bb *b, uint8_t op, uint16_t arg)
{
	bb_put8(b, op);
	bb_put8(b, 0); /* pad */
	bb_put16(b, arg);
}

static inline void bb_macros_end(struct bb *b)
{
	bb_table_end(b);
}

/* MACRO table v2 (§17 macro secrets): each macro header carries a u8 flags + u8
 * reserved after num_steps. bb_macros_begin_v2(count), then per macro a
 * bb_macro_begin_v2(num_steps, flags) followed by num_steps × bb_macro_step,
 * then bb_macros_end. */
static inline void bb_macros_begin_v2(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_MACRO, 2);
	bb_put16(b, count);
}

static inline void bb_macro_begin_v2(struct bb *b, uint16_t num_steps,
				     uint8_t flags)
{
	bb_put16(b, num_steps);
	bb_put8(b, flags);
	bb_put8(b, 0); /* reserved */
}

/* CONDITIONAL table (§44.3): bb_conditionals_begin(count), then bb_conditional
 * per entry, then bb_conditionals_end. Per entry: u8 num_if, u8 then_layer,
 * num_if × u8 if_layer. */
static inline void bb_conditionals_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_CONDITIONAL, 1);
	bb_put16(b, count);
}

static inline void bb_conditional(struct bb *b, const uint8_t *if_layers,
				  uint8_t num_if, uint8_t then_layer)
{
	bb_put8(b, num_if);
	bb_put8(b, then_layer);
	for (uint8_t i = 0; i < num_if; i++) {
		bb_put8(b, if_layers[i]);
	}
}

static inline void bb_conditionals_end(struct bb *b)
{
	bb_table_end(b);
}

/* KEY_OVERRIDE table (§43.5): bb_key_overrides_begin(count), then
 * bb_key_override per entry, then bb_key_overrides_end. Per entry (8 bytes):
 * u8 trigger, u8 trigger_mods, u8 negative_mods, u8 suppressed_mods,
 * u8 replacement, u8 replacement_mods, u16 layers. */
static inline void bb_key_overrides_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_KEY_OVERRIDE, 1);
	bb_put16(b, count);
}

static inline void bb_key_override(struct bb *b, uint8_t trigger,
				   uint8_t trigger_mods, uint8_t negative_mods,
				   uint8_t suppressed_mods, uint8_t replacement,
				   uint8_t replacement_mods, uint16_t layers)
{
	bb_put8(b, trigger);
	bb_put8(b, trigger_mods);
	bb_put8(b, negative_mods);
	bb_put8(b, suppressed_mods);
	bb_put8(b, replacement);
	bb_put8(b, replacement_mods);
	bb_put16(b, layers);
}

static inline void bb_key_overrides_end(struct bb *b)
{
	bb_table_end(b);
}

/* LEADER table (§43.5): bb_leaders_begin(count), then bb_leader per entry, then
 * bb_leaders_end. Per entry: u8 num_usages, u8 pad, u16 output_behavior_index,
 * num_usages × u8 usage. */
static inline void bb_leaders_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_LEADER, 1);
	bb_put16(b, count);
}

static inline void bb_leader(struct bb *b, const uint8_t *usages,
			     uint8_t num_usages, uint16_t output_index)
{
	bb_put8(b, num_usages);
	bb_put8(b, 0); /* pad */
	bb_put16(b, output_index);
	for (uint8_t i = 0; i < num_usages; i++) {
		bb_put8(b, usages[i]);
	}
}

static inline void bb_leaders_end(struct bb *b)
{
	bb_table_end(b);
}

/* ENCODER table (§4a): bb_encoders_begin(count), then bb_encoder per entry, then
 * bb_encoders_end. Per entry (8 bytes): u8 encoder_index, u8 layer, u16 cw_bh,
 * u16 ccw_bh, u16 press_bh — each behavior index into TBL_BEHAVIOR, 0xFFFF for
 * an unbound direction/press. */
static inline void bb_encoders_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_ENCODER, 1);
	bb_put16(b, count);
}

static inline void bb_encoder(struct bb *b, uint8_t encoder_index, uint8_t layer,
			      uint16_t cw_bh, uint16_t ccw_bh, uint16_t press_bh)
{
	bb_put8(b, encoder_index);
	bb_put8(b, layer);
	bb_put16(b, cw_bh);
	bb_put16(b, ccw_bh);
	bb_put16(b, press_bh);
}

static inline void bb_encoders_end(struct bb *b)
{
	bb_table_end(b);
}

/* SLIDER table (slider part design §4b): bb_sliders_begin(count), then
 * bb_slider per entry, then bb_sliders_end. Per entry (10 bytes): u8 slider,
 * u8 layer, u8 kind, u8 arg, u8 min, u8 max, u16 up_bh, u16 down_bh. */
static inline void bb_sliders_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_SLIDER, 1);
	bb_put16(b, count);
}

/* pattern-check: skip test-only emitter; fields stay in wire order */
static inline void bb_slider(struct bb *b, const uint8_t head[6], uint16_t up_bh,
			     uint16_t down_bh)
{
	for (int i = 0; i < 6; i++) {
		bb_put8(b, head[i]);
	}
	bb_put16(b, up_bh);
	bb_put16(b, down_bh);
}

static inline void bb_sliders_end(struct bb *b)
{
	bb_table_end(b);
}

/* MOUSE table (§4b): pointer settings. Header (6 bytes): u16 cpi,
 * u16 auto_layer_timeout_ms, u8 accel_point_count, u8 flags; then
 * accel_point_count × { u16 speed_in, u16 mult_x100 } as a flat u16 array
 * [speed0, mult0, speed1, mult1, ...]. Pass accel=NULL for a header-only table
 * (count 0). */
// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_mouse(struct bb *b, uint16_t cpi,
			    uint16_t auto_layer_timeout_ms, uint8_t flags,
			    const uint16_t *accel, uint8_t accel_point_count)
{
	bb_table_begin(b, REMAPPR_TBL_MOUSE, 1);
	bb_put16(b, cpi);
	bb_put16(b, auto_layer_timeout_ms);
	bb_put8(b, accel_point_count);
	bb_put8(b, flags);
	for (uint8_t i = 0; i < accel_point_count; i++) {
		bb_put16(b, accel[i * 2U]);      /* speed_in  */
		bb_put16(b, accel[i * 2U + 1U]); /* mult_x100 */
	}
	bb_table_end(b);
}

/* TBL_MOUSE version 2: the v1 fields plus the tail (scroll divisor, reserved,
 * 8-entry button map). @p flags are REMAPPR_MOUSE_FLAG_*. */
// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_mouse_v2(struct bb *b, uint16_t cpi, uint8_t flags,
			       const uint16_t *accel, uint8_t accel_point_count,
			       uint8_t scroll_divisor, const uint8_t map[8])
{
	bb_table_begin(b, REMAPPR_TBL_MOUSE, 2);
	bb_put16(b, cpi);
	bb_put16(b, 0); /* auto_layer_timeout_ms */
	bb_put8(b, accel_point_count);
	bb_put8(b, flags);
	for (uint8_t i = 0; i < accel_point_count; i++) {
		bb_put16(b, accel[i * 2U]);
		bb_put16(b, accel[i * 2U + 1U]);
	}
	bb_put8(b, scroll_divisor);
	bb_put8(b, 0); /* reserved */
	for (uint8_t i = 0; i < 8U; i++) {
		bb_put8(b, map[i]);
	}
	bb_table_end(b);
}

/* One TBL_CLUSTER node entry for bb_cluster (§5.2 mode-A). uid points at the
 * first uid_len bytes; the 16-byte wire field is zero-padded. */
struct bb_cluster_node {
	const uint8_t *uid;
	uint8_t  uid_len;
	uint16_t position_base;
	uint8_t  rows;
	uint8_t  cols;
	uint16_t encoder_base;
	uint16_t pointer_base;
};

static inline void bb_cluster(struct bb *b, uint8_t flags,
			      const struct bb_cluster_node *nodes, uint8_t count)
{
	bb_table_begin(b, REMAPPR_TBL_CLUSTER, 1);
	bb_put8(b, count);
	bb_put8(b, flags);
	for (uint8_t i = 0; i < count; i++) {
		bb_put8(b, nodes[i].uid_len);
		for (uint8_t j = 0; j < 16U; j++) {
			bb_put8(b, j < nodes[i].uid_len ? nodes[i].uid[j] : 0U);
		}
		bb_put16(b, nodes[i].position_base);
		bb_put8(b, nodes[i].rows);
		bb_put8(b, nodes[i].cols);
		bb_put16(b, nodes[i].encoder_base);
		bb_put16(b, nodes[i].pointer_base);
	}
	bb_table_end(b);
}

/* TBL_CLUSTER v2 (§5.3): the v1 node entries, then the side map. */
// pattern-check: skip test-only blob builder helper, mirrors bb_cluster
static inline void bb_cluster_v2(struct bb *b, const struct bb_cluster_node *nodes,
				 uint8_t count, const struct remappr_cluster_side *sides,
				 uint8_t side_count)
{
	bb_table_begin(b, REMAPPR_TBL_CLUSTER, 2);
	bb_put8(b, count);
	bb_put8(b, 0U);
	bb_put8(b, side_count);
	bb_put8(b, 0U);
	for (uint8_t i = 0; i < count; i++) {
		bb_put8(b, nodes[i].uid_len);
		for (uint8_t j = 0; j < 16U; j++) {
			bb_put8(b, j < nodes[i].uid_len ? nodes[i].uid[j] : 0U);
		}
		bb_put16(b, nodes[i].position_base);
		bb_put8(b, nodes[i].rows);
		bb_put8(b, nodes[i].cols);
		bb_put16(b, nodes[i].encoder_base);
		bb_put16(b, nodes[i].pointer_base);
	}
	for (uint8_t i = 0; i < side_count; i++) {
		bb_put8(b, sides[i].side);
		bb_put8(b, sides[i].rows);
		bb_put8(b, sides[i].cols);
		bb_put8(b, sides[i].encoder_count);
		bb_put8(b, sides[i].slider_count);
	}
	bb_table_end(b);
}

/* CLUSTER_SEC table (§6 election/roster MAC, N5b): a single 16-byte cluster PSK. */
// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_cluster_psk(struct bb *b, const uint8_t psk[16])
{
	bb_table_begin(b, REMAPPR_TBL_CLUSTER_SEC, 1);
	for (uint8_t i = 0; i < REMAPPR_CLUSTER_PSK_LEN; i++) {
		bb_put8(b, psk[i]);
	}
	bb_table_end(b);
}

/* AUTOCORRECT table (§5.2-E): the serialized trie, carried verbatim. */
// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_autocorrect(struct bb *b, const uint8_t *dict, uint32_t len)
{
	bb_table_begin(b, REMAPPR_TBL_AUTOCORRECT, 1);
	for (uint32_t i = 0; i < len; i++) {
		bb_put8(b, dict[i]);
	}
	bb_table_end(b);
}

/* DONGLE table (device-config plan): a field is written whatever @p set says,
 * so a test can prove the decoder ignores the bytes of a clear field. */
struct bb_dongle {
	uint16_t set;
	uint8_t  flags;
	uint8_t  hid_submit_timeout_ms;
	uint32_t pair_window_ms;
	uint16_t pair_done_replay_ms;
	uint16_t failsafe_ms;
	uint16_t roster_live_ms;
};

// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_dongle(struct bb *b, const struct bb_dongle *d)
{
	bb_table_begin(b, REMAPPR_TBL_DONGLE, 1);
	bb_put16(b, d->set);
	bb_put8(b, d->flags);
	bb_put8(b, d->hid_submit_timeout_ms);
	bb_put32(b, d->pair_window_ms);
	bb_put16(b, d->pair_done_replay_ms);
	bb_put16(b, d->failsafe_ms);
	bb_put16(b, d->roster_live_ms);
	bb_put16(b, 0); /* reserved */
	bb_table_end(b);
}

/* RADIO table (device-config plan, step 2): the 8-byte radio settings, laid
 * out field by field here so the tests pin the wire form independently of the
 * header's own codec. */
struct bb_radio {
	uint16_t set;
	uint8_t  flags;
	uint8_t  input_repeats;
	uint16_t keepalive_ms;
	uint16_t beacon_loss_ms;
};

// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_radio(struct bb *b, const struct bb_radio *r)
{
	bb_table_begin(b, REMAPPR_TBL_RADIO, 1);
	bb_put16(b, r->set);
	bb_put8(b, r->flags);
	bb_put8(b, r->input_repeats);
	bb_put16(b, r->keepalive_ms);
	bb_put16(b, r->beacon_loss_ms);
	bb_table_end(b);
}

struct bb_power {
	uint16_t set;
	uint32_t idle_ms;
	uint32_t sleep_ms;
	uint32_t off_ms;
};

// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_power(struct bb *b, const struct bb_power *p)
{
	bb_table_begin(b, REMAPPR_TBL_POWER, 1);
	bb_put16(b, p->set);
	bb_put8(b, 0);
	bb_put8(b, 0);
	bb_put32(b, p->idle_ms);
	bb_put32(b, p->sleep_ms);
	bb_put32(b, p->off_ms);
	bb_table_end(b);
}

/* PERSONALITY table with just the required first byte. */
// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_personality(struct bb *b, uint8_t personality)
{
	bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(b, personality);
	bb_table_end(b);
}

/* LINK_PROFILE table (§8, N6): base profile byte + per-knob overrides, each
 * {u8 knob, u32 value LE}. Pass ovr=NULL/n=0 for a profile-only table. */
// pattern-check: skip test-only blob builder helper, mirrors sibling bb_* emitters
static inline void bb_link_profile(struct bb *b, uint8_t profile_id,
				   const struct remappr_link_profile_override *ovr,
				   uint8_t n)
{
	bb_table_begin(b, REMAPPR_TBL_LINK_PROFILE, 1);
	bb_put8(b, profile_id);
	bb_put8(b, n);
	for (uint8_t i = 0; i < n; i++) {
		bb_put8(b, ovr[i].knob);
		bb_put32(b, ovr[i].value);
	}
	bb_table_end(b);
}

/* RGB table (per-key static map). @p colors = num_layers*num_positions*3 bytes,
 * row-major [layer][pos] RGB888. Pass per_layer=false for a flat map. */
static inline void bb_rgb(struct bb *b, uint8_t num_layers,
			  uint16_t num_positions, bool per_layer,
			  const uint8_t *colors)
{
	bb_table_begin(b, REMAPPR_TBL_RGB, 1);
	bb_put8(b, REMAPPR_RGB_MODE_PER_KEY);
	bb_put8(b, per_layer ? REMAPPR_RGB_TBL_FLAG_PER_LAYER : 0U);
	bb_put8(b, num_layers);
	bb_put8(b, 0); /* pad */
	bb_put16(b, num_positions);
	bb_put16(b, 0); /* pad */
	for (uint32_t i = 0; i < (uint32_t)num_layers * num_positions * 3U; i++) {
		bb_put8(b, colors[i]);
	}
	bb_table_end(b);
}

/* ACTION_BINDING table (§F): bb_actions_begin(count, num_positions), then
 * bb_action per entry, then bb_actions_end. Per entry (10 bytes):
 * u16 position, u8 kind, u8 reserved, u16 code, u16 arg0, u16 arg1. */
static inline void bb_actions_begin(struct bb *b, uint16_t count,
				    uint16_t num_positions)
{
	bb_table_begin(b, REMAPPR_TBL_ACTION_BINDING, 1);
	bb_put16(b, count);
	bb_put16(b, num_positions);
}

static inline void bb_action(struct bb *b, uint16_t position, uint8_t kind,
			     uint16_t code, uint16_t arg0, uint16_t arg1)
{
	bb_put16(b, position);
	bb_put8(b, kind);
	bb_put8(b, 0); /* reserved */
	bb_put16(b, code);
	bb_put16(b, arg0);
	bb_put16(b, arg1);
}

static inline void bb_actions_end(struct bb *b)
{
	bb_table_end(b);
}

/* POSHOLD table (§28): bb_poshold_begin(count), then bb_poshold per entry, then
 * bb_poshold_end. Per entry: u16 behavior_index, u8 num_positions, u8 pad,
 * num_positions × u16 position. */
static inline void bb_poshold_begin(struct bb *b, uint16_t count)
{
	bb_table_begin(b, REMAPPR_TBL_POSHOLD, 1);
	bb_put16(b, count);
}

static inline void bb_poshold(struct bb *b, uint16_t behavior_index,
			      const uint16_t *positions, uint8_t num_positions)
{
	bb_put16(b, behavior_index);
	bb_put8(b, num_positions);
	bb_put8(b, 0); /* pad */
	for (uint8_t i = 0; i < num_positions; i++) {
		bb_put16(b, positions[i]);
	}
}

static inline void bb_poshold_end(struct bb *b)
{
	bb_table_end(b);
}

#endif /* REMAPPR_TEST_BLOB_BUILDER_H_ */
