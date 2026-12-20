/*
 * Remappr config blob — keymap ENCODER (inverse of keymap_decode.c). Serializes
 * a live struct remappr_keymap back into the little-endian RMBC wire layout so a
 * node can materialize its built-in (DT-derived) keymap as a stored config blob
 * the app can READ and round-trip (§19/§24): a factory-fresh device then exposes
 * its real multi-layer keymap instead of looking empty.
 *
 * Strategy: a 1:1 ("identity") binding. The engine keymap is already the
 * expanded cells[] array (one behavior per layer×position), so the BEHAVIOR
 * table is just cells[] dumped verbatim and the BINDING table is 0,1,2,…  No
 * de-duplication — simpler, and decode_keymap accepts it (idx < num_behaviors
 * holds, num_behaviors == num_cells). SUBS / MACRO / POSHOLD are emitted only
 * when the keymap uses them (and MACRO / POSHOLD only with their behavior
 * family built, lib/behavior/Kconfig); the sub_index / macro-index / trigger lists already
 * carried in the records stay valid because every referenced pool is dumped too.
 *
 * Byte layout MUST stay in lockstep with keymap_decode.c + config_blob.c; the
 * native round-trip test (tests/config_blob) re-decodes every emitted blob.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>

#include <string.h>

/* ---- bounds-checked little-endian writer ---------------------------------- */

struct enc {
	uint8_t *buf;
	size_t   cap;
	size_t   off;
	bool     overflow;
};

static void e_u8(struct enc *e, uint8_t v)
{
	if (e->off + 1U > e->cap) {
		e->overflow = true;
		return;
	}
	e->buf[e->off++] = v;
}

static void e_u16(struct enc *e, uint16_t v)
{
	e_u8(e, (uint8_t)(v & 0xFFU));
	e_u8(e, (uint8_t)((v >> 8) & 0xFFU));
}

static void e_u32(struct enc *e, uint32_t v)
{
	e_u16(e, (uint16_t)(v & 0xFFFFU));
	e_u16(e, (uint16_t)((v >> 16) & 0xFFFFU));
}

static void e_patch32(struct enc *e, size_t at, uint32_t v)
{
	if (at + 4U > e->cap) {
		e->overflow = true;
		return;
	}
	e->buf[at]      = (uint8_t)(v & 0xFFU);
	e->buf[at + 1U] = (uint8_t)((v >> 8) & 0xFFU);
	e->buf[at + 2U] = (uint8_t)((v >> 16) & 0xFFU);
	e->buf[at + 3U] = (uint8_t)((v >> 24) & 0xFFU);
}

/* Open a table frame (id, version) and return the offset of its length field. */
static size_t table_begin(struct enc *e, uint16_t id, uint16_t version)
{
	e_u16(e, id);
	e_u16(e, version);
	size_t len_off = e->off;

	e_u32(e, 0U); /* payload length placeholder, backpatched in table_end() */
	return len_off;
}

static void table_end(struct enc *e, size_t len_off)
{
	if (e->overflow) {
		return;
	}
	e_patch32(e, len_off, (uint32_t)(e->off - (len_off + 4U)));
}

/* One 16-byte BEHAVIOR/SUBS record — mirrors the decode field order exactly. A
 * behavior whose family the image built out does nothing here, so it is
 * stored as what it does (REMAPPR_BH_NONE): the push check refuses its type,
 * and the seed is stored through it. */
static void e_behavior(struct enc *e, const struct remappr_behavior *b)
{
	static const struct remappr_behavior none;

	if (!remappr_behavior_type_present(b->type)) {
		b = &none;
	}
	e_u8(e, b->type);
	e_u8(e, b->flavor);
	e_u8(e, b->flags);
	e_u8(e, b->sub_count);
	e_u16(e, b->tap);
	e_u16(e, b->hold);
	e_u16(e, b->tapping_term_ms);
	e_u16(e, b->quick_tap_ms);
	e_u16(e, b->require_prior_idle_ms);
	e_u16(e, b->sub_index);
}

/* Map an engine behavior type to its TBL_NAMES wire kind (§24). */
static uint8_t name_kind(uint8_t type)
{
	switch (type) {
	case REMAPPR_BH_TAP_DANCE:
		return REMAPPR_NAME_KIND_TAPDANCE;
	case REMAPPR_BH_MOD_MORPH:
		return REMAPPR_NAME_KIND_MODMORPH;
	default:
		return REMAPPR_NAME_KIND_MACRO;
	}
}

int remappr_config_encode_keymap(const struct remappr_keymap *km, uint8_t *buf,
				 size_t cap, uint32_t config_version)
{
	if (km == NULL || buf == NULL) {
		return REMAPPR_CONFIG_ERR_TRUNCATED;
	}
	if (km->num_layers == 0U || km->num_positions == 0U) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	struct enc e = {.buf = buf, .cap = cap, .off = 0U, .overflow = false};
	const uint32_t num_cells = (uint32_t)km->num_layers * km->num_positions;

	/* Reserve the 20-byte header; backpatched once the body is sized. */
	for (size_t i = 0; i < REMAPPR_BLOB_HEADER_LEN; i++) {
		e_u8(&e, 0U);
	}

	/* LAYER: dimensions + §20 timing defaults. */
	size_t lo = table_begin(&e, REMAPPR_TBL_LAYER, 1U);

	e_u16(&e, km->num_layers);
	e_u16(&e, km->num_positions);
	e_u16(&e, km->default_tapping_term_ms);
	e_u16(&e, km->release_debounce_ms);
	e_u16(&e, km->press_debounce_ms);
	e_u16(&e, km->matrix_press_debounce_ms);
	e_u16(&e, km->matrix_release_debounce_ms);
	/* v3 engine timing tail (dlen 24) — kept symmetric with the decoder so a
	 * decode → encode round-trip is byte-stable; old fields stay at offsets
	 * 0..12 so an older reader still finds them. */
	e_u16(&e, km->caps_word_idle_ms);
	e_u16(&e, km->sticky_release_default_ms);
	e_u16(&e, km->macro_default_wait_ms);
	e_u16(&e, km->macro_default_tap_ms);
	e_u16(&e, km->matrix_poll_period_ms);
	/* v4 tail (dlen 30): mouse-key steps, unicode mode, reserved. */
	e_u16(&e, km->mouse_move_step);
	e_u16(&e, km->mouse_scroll_step);
	e_u8(&e, km->unicode_mode);
	e_u8(&e, 0U);
	table_end(&e, lo);

	/* BEHAVIOR: the cells verbatim (identity binding below indexes them 1:1). */
	lo = table_begin(&e, REMAPPR_TBL_BEHAVIOR, 1U);
	e_u16(&e, (uint16_t)num_cells);
	for (uint32_t i = 0; i < num_cells; i++) {
		e_behavior(&e, &km->cells[i]);
	}
	table_end(&e, lo);

	/* BINDING: identity — cell i is behavior i. */
	lo = table_begin(&e, REMAPPR_TBL_BINDING, 1U);
	for (uint32_t i = 0; i < num_cells; i++) {
		e_u16(&e, (uint16_t)i);
	}
	table_end(&e, lo);

#if CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0
	if (km->custom_alt_repeat) {
		if (km->num_alt_pairs > CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		lo = table_begin(&e, REMAPPR_TBL_ALT_REPEAT, 1U);
		e_u16(&e, km->num_alt_pairs);
		for (uint8_t i = 0; i < km->num_alt_pairs; i++) {
			e_u8(&e, km->alt_pairs[i][0]);
			e_u8(&e, km->alt_pairs[i][1]);
		}
		table_end(&e, lo);
	}
#endif

	/* SUBS: composite sub-behaviors (mod-morph / tap-dance), if any. */
	if (km->num_subs > 0U && km->subs != NULL) {
		lo = table_begin(&e, REMAPPR_TBL_SUBS, 1U);
		e_u16(&e, km->num_subs);
		for (uint16_t i = 0; i < km->num_subs; i++) {
			e_behavior(&e, &km->subs[i]);
		}
		table_end(&e, lo);
	}

	/* MACRO: step lists BH_MACRO cells index. v2 framing only if a record
	 * carries a flag (§17 private); otherwise v1 (no per-macro header flags).
	 * Not emitted without the macros family, whose cells went out as NONE. */
	if (REMAPPR_BEHAVIOR_HAS_MACROS && km->num_macros > 0U && km->macros != NULL) {
		bool v2 = false;

		for (uint16_t i = 0; i < km->num_macros; i++) {
			if (km->macros[i].flags != 0U) {
				v2 = true;
				break;
			}
		}
		lo = table_begin(&e, REMAPPR_TBL_MACRO, v2 ? 2U : 1U);
		e_u16(&e, km->num_macros);
		for (uint16_t i = 0; i < km->num_macros; i++) {
			const struct remappr_macro *m = &km->macros[i];

			e_u16(&e, m->num_steps);
			if (v2) {
				e_u8(&e, m->flags);
				e_u8(&e, 0U); /* reserved */
			}
			for (uint16_t k = 0; k < m->num_steps; k++) {
				e_u8(&e, m->steps[k].op);
				e_u8(&e, 0U); /* pad */
				e_u16(&e, m->steps[k].arg);
			}
		}
		table_end(&e, lo);
	}

	/* POSHOLD: per-cell positional hold-trigger lists (§28). One entry per cell
	 * that carries a trigger list; behavior_index == cell index (identity). */
	uint16_t ph_count = 0;

	for (uint32_t i = 0; i < num_cells; i++) {
		if (km->cells[i].num_trigger_positions > 0U) {
			ph_count++;
		}
	}
	/* Only tap-hold cells carry a trigger list. */
	if (REMAPPR_BEHAVIOR_HAS_TAP_HOLD && ph_count > 0U) {
		lo = table_begin(&e, REMAPPR_TBL_POSHOLD, 1U);
		e_u16(&e, ph_count);
		for (uint32_t i = 0; i < num_cells; i++) {
			const struct remappr_behavior *b = &km->cells[i];

			if (b->num_trigger_positions == 0U) {
				continue;
			}
			e_u16(&e, (uint16_t)i);
			e_u8(&e, b->num_trigger_positions);
			e_u8(&e, 0U); /* pad */
			for (uint8_t k = 0; k < b->num_trigger_positions; k++) {
				e_u16(&e, b->trigger_positions[k]);
			}
		}
		table_end(&e, lo);
	}

	/* NAMES: advisory display labels for macros + composites (§24). Emitted
	 * only for entries carrying a name; the firmware decoder ignores this
	 * table entirely (app-facing metadata), so it stays forward-compatible. */
	if (km->num_names > 0U && km->names != NULL) {
		uint16_t named = 0;

		for (uint16_t i = 0; i < km->num_names; i++) {
			if (km->names[i].name != NULL) {
				named++;
			}
		}
		if (named > 0U) {
			lo = table_begin(&e, REMAPPR_TBL_NAMES, 1U);
			e_u16(&e, named);
			for (uint16_t i = 0; i < km->num_names; i++) {
				const struct remappr_name_entry *ne = &km->names[i];
				size_t len;

				if (ne->name == NULL) {
					continue;
				}
				len = strlen(ne->name);
				if (len > 255U) {
					len = 255U;
				}
				e_u8(&e, name_kind(ne->type));
				e_u8(&e, 0U); /* reserved */
				e_u16(&e, ne->ref);
				e_u8(&e, (uint8_t)len);
				for (size_t k = 0; k < len; k++) {
					e_u8(&e, (uint8_t)ne->name[k]);
				}
			}
			table_end(&e, lo);
		}
	}

	if (e.overflow) {
		return REMAPPR_CONFIG_ERR_BUDGET; /* buffer too small */
	}

	/* Header: magic, schema_version | min_reader_version, config_version,
	 * body_len, crc32(body). Mirrors parse_header() in config_blob.c. */
	const uint32_t body_len = (uint32_t)(e.off - REMAPPR_BLOB_HEADER_LEN);

	e_patch32(&e, 0U, REMAPPR_BLOB_MAGIC);
	e_patch32(&e, 4U, 1U | ((uint32_t)REMAPPR_BLOB_READER_VERSION << 16));
	e_patch32(&e, 8U, config_version);
	e_patch32(&e, 12U, body_len);
	e_patch32(&e, 16U,
		  remappr_crc32(&buf[REMAPPR_BLOB_HEADER_LEN], body_len));

	if (e.overflow) {
		return REMAPPR_CONFIG_ERR_BUDGET;
	}
	return (int)e.off;
}
