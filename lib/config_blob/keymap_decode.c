/*
 * Remappr config blob — keymap decoder (see include/remappr/config_blob.h).
 *
 * Expands the BEHAVIOR / LAYER / BINDING / COMBO tables of a validated blob
 * into the engine's read-only structs (lib/behavior), re-checking every bound
 * and cross-table reference. This is the firmware "final gate" (§21): even a
 * blob the compiler swears is good is re-validated before it can drive keys.
 *
 * Table payload layouts (little-endian, table_version 1):
 *
 *   LAYER    : u16 num_layers, u16 num_positions,
 *              u16 default_tapping_term_ms, u16 release_debounce_ms
 *   BEHAVIOR : u16 count, then count × 16-byte record:
 *                u8 type, u8 flavor, u8 flags, u8 sub_count,
 *                u16 tap, u16 hold, u16 tapping_term_ms,
 *                u16 quick_tap_ms, u16 require_prior_idle_ms, u16 sub_index
 *   SUBS     : same framing as BEHAVIOR — sub-behaviors referenced by composite
 *              cells (mod-morph etc., §43.3). Optional. A composite record's
 *              sub_index/sub_count select subs[sub_index .. +sub_count).
 *   BINDING  : (num_layers*num_positions) × u16 behavior_index   (layer-major)
 *   COMBO    : u16 count, then per combo:
 *                u16 num_positions, u16 timeout_ms, u8 layer, u8 _pad,
 *                u16 output_behavior_index, num_positions × u16 position
 *   MACRO    : u16 count, then per macro (§43.5):
 *                v1: u16 num_steps,            num_steps × { u8 op, u8 _pad, u16 arg }
 *                v2: u16 num_steps, u8 flags, u8 _rsv,
 *                                              num_steps × { u8 op, u8 _pad, u16 arg }
 *              op = enum remappr_macro_op; arg = HID usage or delay-ms. A
 *              REMAPPR_BH_MACRO record's `tap` indexes this table. Optional. The
 *              v2 per-macro flags byte carries REMAPPR_MACRO_FLAG_PRIVATE (§17):
 *              a write-only "secret" macro whose step bytes the control read
 *              path redacts (remappr_config_redact_private_macros).
 *   POSHOLD  : u16 count, then per entry (§28):
 *                u16 behavior_index, u8 num_positions, u8 _pad,
 *                num_positions × u16 position
 *              Sets a tap-hold's positional trigger list (only an interrupt at
 *              one of these positions counts toward the hold). Optional; absent
 *              => trigger_positions stays NULL (no gating).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_blob.h>
#include <remappr/behavior.h> /* REMAPPR_BEHAVIOR_LEADER_MAX */

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U
#define BEHAVIOR_RECORD_LEN   16U

/* TBL_MACRO versions: v1 has no per-macro flags; v2 (§17) adds a u8 flags + u8
 * reserved to each macro header, right after num_steps. This firmware reads BOTH
 * (REMAPPR_BLOB_READER_VERSION stays 1 — strictly more capable, no regression).
 * Forward-compat caveat: firmware built BEFORE v2 rejects a v2 macro table
 * (ver != 1 -> ERR_TABLE_VER) and fails the whole decode. A producer that emits
 * private macros for a fleet that may still run pre-v2 firmware must therefore
 * gate the blob with the header's min_reader_version — which in turn requires
 * bumping REMAPPR_BLOB_READER_VERSION here so this firmware advertises it can
 * honor it. (Moot until the TS compiler emits macros at all; see §44/§21.) */
#define MACRO_TBL_V1 1U
#define MACRO_TBL_V2 2U

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/*
 * Decode a BEHAVIOR-format record table (BEHAVIOR or SUBS — identical framing)
 * into @p dst (capacity @p cap). When @p required is false and the table is
 * absent, returns OK with *out_count = 0 (SUBS is optional).
 */
static int decode_record_table(const uint8_t *buf, size_t len, uint16_t table_id,
			       bool required, struct remappr_behavior *dst,
			       uint16_t cap, uint16_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, table_id, &ver, &data, &dlen)) {
		return required ? REMAPPR_CONFIG_ERR_MISSING : REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint16_t count = rd_u16(&data[0]);

	if ((uint32_t)count * BEHAVIOR_RECORD_LEN > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (count > cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	for (uint16_t i = 0; i < count; i++) {
		const uint8_t *r = &data[2U + (uint32_t)i * BEHAVIOR_RECORD_LEN];
		struct remappr_behavior *b = &dst[i];

		memset(b, 0, sizeof(*b));
		b->type      = r[0];
		b->flavor    = r[1];
		b->flags     = r[2];
		b->sub_count = r[3];
		b->tap                   = rd_u16(&r[4]);
		b->hold                  = rd_u16(&r[6]);
		b->tapping_term_ms       = rd_u16(&r[8]);
		b->quick_tap_ms          = rd_u16(&r[10]);
		b->require_prior_idle_ms = rd_u16(&r[12]);
		b->sub_index             = rd_u16(&r[14]);
		/* positional trigger handling lands later */
		b->trigger_positions = NULL;
		b->num_trigger_positions = 0U;
	}

	*out_count = count;
	return REMAPPR_CONFIG_OK;
}

/* Every composite record's sub range must land inside the subs pool (§21). */
static int validate_composite_refs(const struct remappr_behavior *recs,
				   uint16_t n, uint16_t num_subs)
{
	for (uint16_t i = 0; i < n; i++) {
		const struct remappr_behavior *b = &recs[i];

		if (b->sub_count == 0U) {
			continue;
		}
		if ((uint32_t)b->sub_index + b->sub_count > num_subs) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
	}
	return REMAPPR_CONFIG_OK;
}

/* Every REMAPPR_BH_MACRO record's `tap` must index a decoded macro (§21). */
static int validate_macro_refs(const struct remappr_behavior *recs,
			       uint16_t n, uint16_t num_macros)
{
	for (uint16_t i = 0; i < n; i++) {
		if (recs[i].type == REMAPPR_BH_MACRO &&
		    recs[i].tap >= num_macros) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
	}
	return REMAPPR_CONFIG_OK;
}

/* Decode the optional TBL_MACRO into the macros + shared macro_steps pools. */
static int decode_macros(const uint8_t *buf, size_t len,
			 const struct remappr_config_pools *pools,
			 uint16_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t steps_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_MACRO, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* macros are optional */
	}
	if (ver != MACRO_TBL_V1 && ver != MACRO_TBL_V2) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	/* v2 prepends a u8 flags + u8 reserved to each macro header (§17). */
	const uint32_t mac_hdr = (ver >= MACRO_TBL_V2) ? 4U : 2U;

	count = rd_u16(&data[0]);
	if (count > pools->macros_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < mac_hdr) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint16_t ns = rd_u16(&data[off]);
		uint8_t flags = (ver >= MACRO_TBL_V2) ? data[off + 2U] : 0U;

		off += mac_hdr;
		if ((uint32_t)ns * 4U > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (steps_used + ns > pools->macro_steps_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		struct remappr_macro_step *steps =
			&pools->macro_steps[steps_used];

		for (uint16_t k = 0; k < ns; k++) {
			const uint8_t *r = &data[off + (uint32_t)k * 4U];

			steps[k].op = r[0];
			steps[k].arg = rd_u16(&r[2]);
		}
		off += (uint32_t)ns * 4U;
		steps_used = (uint16_t)(steps_used + ns);

		pools->macros[i].steps = ns > 0U ? steps : NULL;
		pools->macros[i].num_steps = ns;
		pools->macros[i].flags = flags;
	}

	*out_count = count;
	return REMAPPR_CONFIG_OK;
}

/* §17 macro secrets: zero, within a chunk of the active blob, the STEP bytes of
 * every macro flagged PRIVATE in a TBL_MACRO v2 table. @p data holds blob bytes
 * [@p off, @p off + @p n); structural fields (table/macro headers, num_steps,
 * flags) are left intact so the host still sees each macro's shape — only the
 * op/arg secret payload is hidden, so a private macro "can never be read back"
 * over the control protocol. A no-op when the blob has no macro table or carries
 * only the legacy v1 (flag-less) table. The blob must already be validated (the
 * store only hands out validated active bytes); bounds are re-checked defensively. */
void remappr_config_redact_private_macros(const uint8_t *blob, size_t blob_len,
					  uint32_t off, uint8_t *data, size_t n)
{
	const uint8_t *tbl;
	uint32_t dlen, p;
	uint16_t ver, count;
	uint64_t tbl_off, win_lo, win_hi;

	if (blob == NULL || data == NULL || n == 0U) {
		return;
	}
	if (!remappr_blob_find_table(blob, blob_len, REMAPPR_TBL_MACRO, &ver,
				     &tbl, &dlen)) {
		return; /* no macros to hide */
	}
	if (ver < MACRO_TBL_V2 || dlen < 2U) {
		return; /* v1 has no private flag */
	}

	tbl_off = (uint64_t)(uintptr_t)(tbl - blob); /* payload's blob-absolute offset */
	win_lo = (uint64_t)off;
	win_hi = (uint64_t)off + (uint64_t)n;

	count = rd_u16(&tbl[0]);
	p = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - p < 4U) {
			return; /* malformed (a validated blob never reaches here) */
		}
		uint16_t ns = rd_u16(&tbl[p]);
		uint8_t flags = tbl[p + 2U];

		p += 4U;
		if ((uint32_t)ns * 4U > dlen - p) {
			return;
		}
		if (flags & REMAPPR_MACRO_FLAG_PRIVATE) {
			/* This macro's step bytes in blob-absolute coordinates, clipped
			 * to the returned window, mapped back into @p data. */
			uint64_t a = tbl_off + p;
			uint64_t b = a + (uint64_t)ns * 4U;
			uint64_t lo = a > win_lo ? a : win_lo;
			uint64_t hi = b < win_hi ? b : win_hi;

			for (uint64_t q = lo; q < hi; q++) {
				data[(size_t)(q - win_lo)] = 0U;
			}
		}
		p += (uint32_t)ns * 4U;
	}
}

static int decode_combos(const uint8_t *buf, size_t len,
			 const struct remappr_config_pools *pools,
			 uint16_t num_behaviors, uint16_t num_positions,
			 uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t pos_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_COMBO, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* combos are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->combos_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 8U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint16_t np      = rd_u16(&data[off]);
		uint16_t timeout = rd_u16(&data[off + 2]);
		uint8_t  layer   = data[off + 4];
		uint16_t out_idx = rd_u16(&data[off + 6]);

		off += 8U;
		if ((uint32_t)np * 2U > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (out_idx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (pos_used + np > pools->combo_positions_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		uint16_t *plist = &pools->combo_positions[pos_used];

		for (uint16_t k = 0; k < np; k++) {
			uint16_t p = rd_u16(&data[off + (uint32_t)k * 2U]);

			if (p >= num_positions) {
				return REMAPPR_CONFIG_ERR_REFERENCE;
			}
			plist[k] = p;
		}
		off += (uint32_t)np * 2U;
		pos_used = (uint16_t)(pos_used + np);

		struct remappr_combo *c = &pools->combos[i];

		memset(c, 0, sizeof(*c));
		c->positions     = plist;
		c->num_positions = (uint8_t)np;
		c->timeout_ms    = timeout;
		c->layer         = layer;
		c->output        = pools->behaviors[out_idx];
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}

/* CONDITIONAL: optional tri-layer table (§44.3). Wire per conditional:
 * u8 num_if, u8 then_layer, num_if × u8 if_layer. All layer indices must be
 * < num_layers. The if-layer lists are packed into pools->conditional_if. */
static int decode_conditionals(const uint8_t *buf, size_t len,
			       const struct remappr_config_pools *pools,
			       uint16_t num_layers, uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t if_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_CONDITIONAL, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* conditional layers are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->conditionals_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 2U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint8_t num_if     = data[off];
		uint8_t then_layer = data[off + 1];

		off += 2U;
		if (num_if == 0U) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		if ((uint32_t)num_if > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (then_layer >= num_layers) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (if_used + num_if > pools->conditional_if_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		uint8_t *iflist = &pools->conditional_if[if_used];

		for (uint8_t k = 0; k < num_if; k++) {
			uint8_t l = data[off + k];

			if (l >= num_layers) {
				return REMAPPR_CONFIG_ERR_REFERENCE;
			}
			iflist[k] = l;
		}
		off += num_if;
		if_used = (uint16_t)(if_used + num_if);

		struct remappr_conditional *c = &pools->conditionals[i];

		c->if_layers  = iflist;
		c->num_if     = num_if;
		c->then_layer = then_layer;
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}

/* KEY_OVERRIDE: optional table (§43.5). Wire is u16 count then fixed 8-byte
 * records: u8 trigger, u8 trigger_mods, u8 negative_mods, u8 suppressed_mods,
 * u8 replacement, u8 replacement_mods, u16 layers (enabled-layer bitmask, 0 =
 * any). The layer mask may only reference layers < num_layers. */
#define KEY_OVERRIDE_REC_LEN 8U

static int decode_key_overrides(const uint8_t *buf, size_t len,
				const struct remappr_config_pools *pools,
				uint16_t num_layers, uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_KEY_OVERRIDE, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* key overrides are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->key_overrides_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if ((uint32_t)count * KEY_OVERRIDE_REC_LEN > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		struct remappr_key_override *ko = &pools->key_overrides[i];
		uint16_t layers = rd_u16(&data[off + 6U]);

		/* The layer mask must not name a layer the keymap lacks. */
		if (num_layers < 16U &&
		    (layers >> num_layers) != 0U) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}

		ko->trigger          = data[off + 0U];
		ko->trigger_mods     = data[off + 1U];
		ko->negative_mods    = data[off + 2U];
		ko->suppressed_mods  = data[off + 3U];
		ko->replacement      = data[off + 4U];
		ko->replacement_mods = data[off + 5U];
		ko->layers           = layers;
		off += KEY_OVERRIDE_REC_LEN;
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}

/* LEADER: optional table (§43.5). Wire is u16 count then per sequence:
 * u8 num_usages, u8 _pad, u16 output_behavior_index, num_usages × u8 usage.
 * The output index references the decoded BEHAVIOR table (like combos); the
 * usage lists are packed into pools->leader_usages. */
static int decode_leaders(const uint8_t *buf, size_t len,
			  const struct remappr_config_pools *pools,
			  uint16_t num_behaviors, uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t u_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LEADER, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* leader sequences are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->leaders_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 4U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint8_t  num_usages = data[off];
		uint16_t out_idx     = rd_u16(&data[off + 2]);

		off += 4U;
		if (num_usages == 0U ||
		    num_usages > REMAPPR_BEHAVIOR_LEADER_MAX) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		if ((uint32_t)num_usages > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (out_idx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (u_used + num_usages > pools->leader_usages_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		uint8_t *ulist = &pools->leader_usages[u_used];

		for (uint8_t k = 0; k < num_usages; k++) {
			ulist[k] = data[off + k];
		}
		off += num_usages;
		u_used = (uint16_t)(u_used + num_usages);

		struct remappr_leader_seq *s = &pools->leaders[i];

		s->usages     = ulist;
		s->num_usages = num_usages;
		s->output     = pools->behaviors[out_idx];
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}

/* POSHOLD: optional positional hold-trigger table (§28). Wire is u16 count then
 * per entry: u16 behavior_index, u8 num_positions, u8 _pad, num_positions × u16
 * position. Sets the trigger_positions list on the referenced BEHAVIOR record
 * so the binding copy in decode_keymap() carries it into the cell; positions
 * are packed into pools->trigger_positions and each must be < num_positions.
 * Absent table (or a behavior not named here) leaves trigger_positions = NULL,
 * i.e. no positional gating — the prior behavior. */
static int decode_poshold(const uint8_t *buf, size_t len,
			  const struct remappr_config_pools *pools,
			  uint16_t num_behaviors, uint16_t num_positions)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t pos_used = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_POSHOLD, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* positional hold lists are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 4U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint16_t bidx = rd_u16(&data[off]);
		uint8_t  np   = data[off + 2];

		off += 4U;
		if (bidx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (np == 0U) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		if ((uint32_t)np * 2U > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (pos_used + np > pools->trigger_positions_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		uint16_t *plist = &pools->trigger_positions[pos_used];

		for (uint8_t k = 0; k < np; k++) {
			uint16_t p = rd_u16(&data[off + (uint32_t)k * 2U]);

			if (p >= num_positions) {
				return REMAPPR_CONFIG_ERR_REFERENCE;
			}
			plist[k] = p;
		}
		off += (uint32_t)np * 2U;
		pos_used = (uint16_t)(pos_used + np);

		pools->behaviors[bidx].trigger_positions = plist;
		pools->behaviors[bidx].num_trigger_positions = np;
	}

	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_keymap(const uint8_t *buf, size_t len,
				 const struct remappr_config_pools *pools,
				 struct remappr_keymap *out_km)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;
	int rc;

	rc = remappr_blob_validate(buf, len, NULL);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* LAYER: dimensions. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LAYER, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 8U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	uint16_t num_layers = rd_u16(&data[0]);
	uint16_t num_positions = rd_u16(&data[2]);
	uint16_t default_term_ms = rd_u16(&data[4]);
	uint16_t release_debounce_ms = rd_u16(&data[6]);

	if (num_layers == 0U || num_positions == 0U) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	uint32_t num_cells = (uint32_t)num_layers * num_positions;

	if (num_cells > pools->cells_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	/* BEHAVIOR: the record pool the bindings index into. */
	uint16_t num_behaviors;

	rc = decode_record_table(buf, len, REMAPPR_TBL_BEHAVIOR, true,
				 pools->behaviors, pools->behaviors_cap,
				 &num_behaviors);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* SUBS: optional pool of sub-behaviors for composite cells (§43.3). */
	uint16_t num_subs;

	rc = decode_record_table(buf, len, REMAPPR_TBL_SUBS, false,
				 pools->subs, pools->subs_cap, &num_subs);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* Composite refs (mod-morph etc.) in both pools must stay in subs[]. */
	rc = validate_composite_refs(pools->behaviors, num_behaviors, num_subs);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	rc = validate_composite_refs(pools->subs, num_subs, num_subs);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* MACRO: optional pool of step lists; BH_MACRO cells index it (§43.5). */
	uint16_t num_macros;

	rc = decode_macros(buf, len, pools, &num_macros);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	rc = validate_macro_refs(pools->behaviors, num_behaviors, num_macros);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	rc = validate_macro_refs(pools->subs, num_subs, num_macros);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* POSHOLD: optional positional hold-trigger lists. Patches the BEHAVIOR
	 * records IN PLACE, so it must run before the binding copy below carries
	 * them into the cells. */
	rc = decode_poshold(buf, len, pools, num_behaviors, num_positions);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* BINDING: one behavior index per cell (layer-major), expanded inline. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_BINDING, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen != num_cells * 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	for (uint32_t i = 0; i < num_cells; i++) {
		uint16_t idx = rd_u16(&data[i * 2U]);

		if (idx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		pools->cells[i] = pools->behaviors[idx];
	}

	/* COMBO: optional. */
	uint8_t num_combos;

	rc = decode_combos(buf, len, pools, num_behaviors, num_positions,
			   &num_combos);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* CONDITIONAL: optional tri-layers (§44.3). */
	uint8_t num_conditionals;

	rc = decode_conditionals(buf, len, pools, num_layers, &num_conditionals);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* KEY_OVERRIDE: optional (§43.5). */
	uint8_t num_key_overrides;

	rc = decode_key_overrides(buf, len, pools, num_layers,
				  &num_key_overrides);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* LEADER: optional (§43.5). */
	uint8_t num_leaders;

	rc = decode_leaders(buf, len, pools, num_behaviors, &num_leaders);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	memset(out_km, 0, sizeof(*out_km));
	out_km->cells = pools->cells;
	out_km->num_layers = (uint8_t)num_layers;
	out_km->num_positions = num_positions;
	out_km->combos = num_combos > 0U ? pools->combos : NULL;
	out_km->num_combos = num_combos;
	out_km->subs = num_subs > 0U ? pools->subs : NULL;
	out_km->num_subs = num_subs;
	out_km->macros = num_macros > 0U ? pools->macros : NULL;
	out_km->num_macros = num_macros;
	out_km->conditionals =
		num_conditionals > 0U ? pools->conditionals : NULL;
	out_km->num_conditionals = num_conditionals;
	out_km->key_overrides =
		num_key_overrides > 0U ? pools->key_overrides : NULL;
	out_km->num_key_overrides = num_key_overrides;
	out_km->leaders = num_leaders > 0U ? pools->leaders : NULL;
	out_km->num_leaders = num_leaders;
	out_km->default_tapping_term_ms = default_term_ms;
	out_km->release_debounce_ms = release_debounce_ms;

	return REMAPPR_CONFIG_OK;
}
