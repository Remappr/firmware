/*
 * Remappr keymap-DSL parser (keymap-dsl §5/§6) — pure C, native_sim-tested.
 *
 * Algorithm only: the devicetree token / definition arrays are built by the
 * app (app/remappr/src/node/keyboard) and handed in; this file walks them into geometry
 * and engine cells. See include/remappr/keymap_parse.h for the contract.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdlib.h> /* abs */

#include <remappr/keymap_parse.h>
#include <dt-bindings/remappr/layout.h>   /* REMAPPR_PLACE_* token kinds */
#include <dt-bindings/remappr/behavior.h> /* RBH_* (== enum remappr_behavior_type) */

/* 1/100 scaling shared by distance (1.0u = 100) and rotation (1deg = 100). */
#define KMP_CENTI 100U

/* ---- Physical layout (§6) ------------------------------------------------ */

/* Grid width at @p row: a per-row count when `rows` is given, else the flat
 * `columns` wrap. */
static uint16_t row_width(const struct remappr_layout_grid *grid, uint16_t row)
{
	if (grid->rows != NULL && row < grid->nrows) {
		return grid->rows[row];
	}
	return grid->columns;
}

void remappr_layout_build(const struct remappr_place_tok *toks, size_t ntoks,
			  const struct remappr_layout_grid *grid,
			  struct remappr_key_geom *out, size_t npos)
{
	uint16_t col = 0, row = 0;
	int cur = -1; /* index of the key currently being built */

	/* Deterministic geometry for any position that never gets an &at (the
	 * caller asserts one per position, but keep the contract self-contained). */
	for (size_t k = 0; k < npos; k++) {
		out[k] = (struct remappr_key_geom){0};
	}

	for (size_t i = 0; i < ntoks; i++) {
		const struct remappr_place_tok *t = &toks[i];
		uint16_t v = t->val;

		switch (t->kind) {
		case REMAPPR_PLACE_AT:
			if (++cur >= (int)npos) {
				return; /* caller asserts equal; guard anyway */
			}
			out[cur].x = (uint16_t)(col * KMP_CENTI);
			out[cur].y = (uint16_t)(row * KMP_CENTI);
			out[cur].w = KMP_CENTI;
			out[cur].h = KMP_CENTI;
			out[cur].rotation = 0;
			out[cur].rotx = UINT16_MAX; /* sentinel: pivot unset */
			out[cur].roty = UINT16_MAX;
			if (++col >= row_width(grid, row)) { /* advance past slot */
				col = 0;
				row++;
			}
			break;
		case REMAPPR_PLACE_SKIP:
			if (++col >= row_width(grid, row)) {
				col = 0;
				row++;
			}
			break;
		case REMAPPR_PLACE_X:
			if (cur >= 0) {
				out[cur].x = (uint16_t)(v * KMP_CENTI);
				col = (uint16_t)(v + 1); /* reseed: next slot after */
			}
			break;
		case REMAPPR_PLACE_Y:
			if (cur >= 0) {
				out[cur].y = (uint16_t)(v * KMP_CENTI);
				row = v; /* reseed row */
			}
			break;
		case REMAPPR_PLACE_W:
			if (cur >= 0) {
				out[cur].w = (uint16_t)(v * KMP_CENTI);
			}
			break;
		case REMAPPR_PLACE_H:
			if (cur >= 0) {
				out[cur].h = (uint16_t)(v * KMP_CENTI);
			}
			break;
		case REMAPPR_PLACE_ROT:
			if (cur >= 0) {
				out[cur].rotation = (uint16_t)(v * KMP_CENTI);
			}
			break;
		case REMAPPR_PLACE_ROTX:
			if (cur >= 0) {
				out[cur].rotx = (uint16_t)(v * KMP_CENTI);
			}
			break;
		case REMAPPR_PLACE_ROTY:
			if (cur >= 0) {
				out[cur].roty = (uint16_t)(v * KMP_CENTI);
			}
			break;
		default:
			break;
		}
	}

	/* Default each unset pivot to the key centre (top-left + half-size). */
	for (size_t k = 0; k < npos; k++) {
		if (out[k].rotx == UINT16_MAX) {
			out[k].rotx = (uint16_t)(out[k].x + out[k].w / 2U);
		}
		if (out[k].roty == UINT16_MAX) {
			out[k].roty = (uint16_t)(out[k].y + out[k].h / 2U);
		}
	}
}

/* Lowest edge a placed key can reach: its rect bottom, or for a rotated key a
 * bound no turn about its pivot can pass (the pivot plus the farthest corner's
 * |dx| + |dy|). Integer only; a loose row may sit a little lower than needed
 * under a rotated key, never on it. */
static uint32_t key_bottom(const struct remappr_key_geom *k)
{
	if (k->rotation == 0U) {
		return (uint32_t)k->y + k->h;
	}
	const int32_t xs[2] = {k->x, (int32_t)k->x + k->w};
	const int32_t ys[2] = {k->y, (int32_t)k->y + k->h};
	uint32_t reach = 0;

	for (int i = 0; i < 4; i++) {
		const int32_t dx = xs[i & 1] - (int32_t)k->rotx;
		const int32_t dy = ys[i >> 1] - (int32_t)k->roty;
		const uint32_t d = (uint32_t)(abs(dx) + abs(dy));

		reach = (d > reach) ? d : reach;
	}
	return (uint32_t)k->roty + reach;
}

void remappr_layout_place_loose(struct remappr_key_geom *g, size_t npos)
{
	uint32_t bottom = 0;
	bool placed = false;

	for (size_t k = 0; k < npos; k++) {
		if (g[k].w == 0U) {
			continue;
		}
		const uint32_t b = key_bottom(&g[k]);

		bottom = (b > bottom) ? b : bottom;
		placed = true;
	}

	/* A quarter unit of air under the board, none when nothing is placed. */
	const uint16_t y = (uint16_t)(placed ? bottom + KMP_CENTI / 4U : 0U);
	uint16_t x = 0;

	for (size_t k = 0; k < npos; k++) {
		if (g[k].w != 0U) {
			continue;
		}
		g[k] = (struct remappr_key_geom){
			.x = x, .y = y, .w = KMP_CENTI, .h = KMP_CENTI,
			.rotx = (uint16_t)(x + KMP_CENTI / 2U),
			.roty = (uint16_t)(y + KMP_CENTI / 2U),
		};
		x = (uint16_t)(x + KMP_CENTI);
	}
}

/* ---- Actions (§5.2) ------------------------------------------------------ */

/* A MODS param accepts one modifier USAGE (RK_LSHIFT…) or a prebuilt mask;
 * convert the usage form to its mask bit (keys.h note). */
static uint8_t mods_param(uint16_t v)
{
	return REMAPPR_USAGE_IS_MOD(v) ? REMAPPR_USAGE_MOD_BIT(v) : (uint8_t)v;
}

struct remappr_behavior remappr_map_action(const struct remappr_act_tok *t)
{
	struct remappr_behavior b = { .type = t->type };

	switch (t->type) {
	case REMAPPR_BH_KEY:
	case REMAPPR_BH_KEY_TOGGLE:
	case REMAPPR_BH_SYSTEM:
	case REMAPPR_BH_LEADER:
	case REMAPPR_BH_GUI_LOCK:   /* tap = lock action (RLK_*)   */
	case REMAPPR_BH_SECURE:     /* tap = lock action (RLK_*)   */
	case REMAPPR_BH_TUNE_TERM:  /* tap = new tap/hold term ms  */
	case REMAPPR_BH_UNICODE:    /* tap = BMP codepoint         */
	case REMAPPR_BH_AUTOCORRECT: /* tap = lock action (RLK_*)  */
	case REMAPPR_BH_MACRO_RECORD: /* tap = dynamic-macro slot  */
	case REMAPPR_BH_MACRO_PLAY:   /* tap = dynamic-macro slot  */
	case REMAPPR_BH_CONSUMER:   /* tap = Consumer-page usage (RC_*) */
	case REMAPPR_BH_SYS_CTRL:   /* tap = GD System Control usage (RSC_*) */
	case REMAPPR_BH_STICKY_KEY: /* tap = one-shot key usage (RK_*) */
		b.tap = t->p0;
		break;
	case REMAPPR_BH_MOMENTARY:
	case REMAPPR_BH_TO:
	case REMAPPR_BH_TOGGLE_LAYER:
	case REMAPPR_BH_STICKY_LAYER:
	case REMAPPR_BH_LAYER_TAP_TOGGLE:
	case REMAPPR_BH_TO_SAVED:
	case REMAPPR_BH_AUTO_LAYER:
		b.hold = t->p0; /* layer index */
		break;
	case REMAPPR_BH_LAYER_MOD:
		/* &layermod L MODS: p0 = layer (raw), p1 = MODS (usage or mask). */
		b.hold = t->p0;
		b.tap = mods_param(t->p1);
		break;
	case REMAPPR_BH_STICKY_MOD:
		b.hold = mods_param(t->p0);
		break;
	case REMAPPR_BH_MOD_TAP:
	case REMAPPR_BH_AUTO_SHIFT:
	case REMAPPR_BH_KEY_MODS:
		/* &mods / &modtap / &autoshift: p0 = MODS (usage or mask), p1 = K. */
		b.hold = mods_param(t->p0);
		b.tap = t->p1;
		break;
	case REMAPPR_BH_LAYER_TAP:
		b.hold = t->p0; /* layer index */
		b.tap = t->p1;  /* keycode */
		break;
	case REMAPPR_BH_OUTPUT:
		/* &output: tap = route/verb (enum remappr_output_action),
		 * hold = profile index (0 when unspecified). §5.2-H. */
		b.tap = t->p0;
		b.hold = t->p1;
		break;
	case REMAPPR_BH_MOUSE:
		/* &mouse: tap = op (enum remappr_mouse_op),
		 * hold = button/direction code. §5.2-F. */
		b.tap = t->p0;
		b.hold = t->p1;
		break;
	case REMAPPR_BH_LIGHTING:
		/* &light: tap = action (enum remappr_lighting_action),
		 * hold = target. hue/sat/val are applied after the tail. §5.2-G. */
		b.tap = t->p0;
		b.hold = t->p1;
		break;
	/* DSL-only granular sugar (§5.2-F/G/I): lower to a canonical engine type
	 * with a fixed op/target. b.type is overwritten from the pseudo value, so
	 * downstream (blob, engine, composites) only ever sees real types. */
	case RBH_MOUSE_BTN:
		b.type = REMAPPR_BH_MOUSE;
		b.tap = REMAPPR_MOUSE_KEY;
		b.hold = t->p0; /* button (RMB_*) */
		break;
	case RBH_MOUSE_MOVE:
		b.type = REMAPPR_BH_MOUSE;
		b.tap = REMAPPR_MOUSE_MOVE;
		b.hold = t->p0; /* direction (RMD_*) */
		break;
	case RBH_MOUSE_SCROLL:
		b.type = REMAPPR_BH_MOUSE;
		b.tap = REMAPPR_MOUSE_SCROLL;
		b.hold = t->p0; /* direction (RMD_*) */
		break;
	case RBH_DRAGSCROLL:
		b.type = REMAPPR_BH_MOUSE;
		b.tap = REMAPPR_MOUSE_DRAGSCROLL; /* held mode: motion -> scroll */
		b.hold = 0;
		break;
	/* §5.2-J peripherals: lower to BH_PERIPHERAL with a fixed kind; the verb's
	 * argument rides in hold (p0), forwarded to the app's peripheral sink. */
	case RBH_ENCODER:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_ENCODER;
		b.hold = t->p0;
		break;
	case RBH_DIPSWITCH:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_DIPSWITCH;
		b.hold = t->p0;
		break;
	case RBH_HAPTIC:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_HAPTIC;
		b.hold = t->p0;
		break;
	case RBH_AUDIO:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_AUDIO;
		b.hold = t->p0;
		break;
	case RBH_JOYSTICK:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_JOYSTICK;
		b.hold = t->p0;
		break;
	case RBH_MIDI:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_MIDI;
		b.hold = t->p0;
		break;
	case RBH_STENO:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_STENO;
		b.hold = t->p0;
		break;
	case RBH_SEQUENCER:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_SEQUENCER;
		b.hold = t->p0;
		break;
	case RBH_WPM:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_WPM;
		b.hold = t->p0;
		break;
	case RBH_RAWHID:
		b.type = REMAPPR_BH_PERIPHERAL;
		b.tap = REMAPPR_PERIPH_RAWHID;
		b.hold = t->p0;
		break;
	case RBH_BACKLIGHT:
		b.type = REMAPPR_BH_LIGHTING;
		b.tap = t->p0; /* enum remappr_lighting_action */
		b.hold = REMAPPR_LIGHT_BACKLIGHT;
		break;
	case RBH_LEDMATRIX:
		b.type = REMAPPR_BH_LIGHTING;
		b.tap = t->p0;
		b.hold = REMAPPR_LIGHT_PER_KEY;
		break;
	case RBH_INDICATOR:
		b.type = REMAPPR_BH_LIGHTING;
		b.tap = t->p0;
		b.hold = REMAPPR_LIGHT_INDICATOR;
		break;
	case RBH_SOFTOFF:
		b.type = REMAPPR_BH_SYSTEM;
		b.tap = REMAPPR_SYS_SOFT_OFF;
		break;
	case RBH_EXTPOWER:
		b.type = REMAPPR_BH_SYSTEM;
		b.tap = REMAPPR_SYS_EXT_POWER_TOGGLE;
		break;
	case RBH_CLEARSTORAGE:
		b.type = REMAPPR_BH_SYSTEM;
		b.tap = REMAPPR_SYS_CLEAR_STORAGE;
		break;
	case RBH_DEBUG:
		b.type = REMAPPR_BH_SYSTEM;
		b.tap = REMAPPR_SYS_DEBUG_TOGGLE;
		break;
	case RBH_NKRO:
		b.type = REMAPPR_BH_SYSTEM;
		b.tap = REMAPPR_SYS_NKRO_TOGGLE;
		break;
	case RBH_SWAPKEYS:
		b.type = REMAPPR_BH_SYSTEM;
		b.tap = REMAPPR_SYS_SWAP_KEYS;
		break;
	case RBH_UNPAIR:
		b.type = REMAPPR_BH_SYSTEM;
		b.tap = REMAPPR_SYS_UNPAIR;
		break;
	default: /* TRANS / NONE / KEY_REPEAT / CAPS_WORD / ALT_REPEAT / LAYER_LOCK:
		  * no params */
		break;
	}

	/* Tap-hold tuning (§5.6); 0 term => keymap default. The engine ignores
	 * these on behaviors that are not tap-hold. */
	b.tapping_term_ms = t->term_ms;
	b.quick_tap_ms = t->quick_tap_ms;
	b.require_prior_idle_ms = t->prior_idle_ms;
	b.flavor = t->flavor;

	/* Positional-hold (§5.6/§28): borrow the caller's position list. The engine
	 * ignores it on behaviors that are not tap-hold. */
	b.trigger_positions = t->trigger_positions;
	b.num_trigger_positions = t->num_trigger_positions;

	/* &light COLOR/SET (§5.2-G): pack hue/sat/val into the fields the engine
	 * reads back as the lighting event. Overrides the tuning copy above — a
	 * lighting action is never tap-hold, so the slots are free. Keyed off the
	 * resolved b.type so the &backlight / &ledmatrix sugar (lowered above) packs
	 * colour too; bare verbs default hue/sat/val to 0. */
	if (b.type == REMAPPR_BH_LIGHTING) {
		b.tapping_term_ms = t->hue;
		b.quick_tap_ms = t->sat;
		b.require_prior_idle_ms = t->val;
	}
	return b;
}

/* ---- Text (§5.2-D &type) ------------------------------------------------- */

#define KMP_LSHIFT_USAGE 0xE1U /* RK_LSHIFT */

uint8_t remappr_char_to_usage(char c, bool *shift)
{
	*shift = false;

	if (c >= 'a' && c <= 'z') {
		return (uint8_t)(0x04U + (c - 'a'));
	}
	if (c >= 'A' && c <= 'Z') {
		*shift = true;
		return (uint8_t)(0x04U + (c - 'A'));
	}
	if (c >= '1' && c <= '9') {
		return (uint8_t)(0x1EU + (c - '1'));
	}

	switch (c) {
	case '0':  return 0x27U;
	case ' ':  return 0x2CU;
	case '\n': return 0x28U; /* Enter */
	case '\t': return 0x2BU; /* Tab   */
	case '-':  return 0x2DU;
	case '=':  return 0x2EU;
	case '[':  return 0x2FU;
	case ']':  return 0x30U;
	case '\\': return 0x31U;
	case ';':  return 0x33U;
	case '\'': return 0x34U;
	case '`':  return 0x35U;
	case ',':  return 0x36U;
	case '.':  return 0x37U;
	case '/':  return 0x38U;
	/* Shifted glyphs share the unshifted usage + Shift. */
	case '!': *shift = true; return 0x1EU;
	case '@': *shift = true; return 0x1FU;
	case '#': *shift = true; return 0x20U;
	case '$': *shift = true; return 0x21U;
	case '%': *shift = true; return 0x22U;
	case '^': *shift = true; return 0x23U;
	case '&': *shift = true; return 0x24U;
	case '*': *shift = true; return 0x25U;
	case '(': *shift = true; return 0x26U;
	case ')': *shift = true; return 0x27U;
	case '_': *shift = true; return 0x2DU;
	case '+': *shift = true; return 0x2EU;
	case '{': *shift = true; return 0x2FU;
	case '}': *shift = true; return 0x30U;
	case '|': *shift = true; return 0x31U;
	case ':': *shift = true; return 0x33U;
	case '"': *shift = true; return 0x34U;
	case '~': *shift = true; return 0x35U;
	case '<': *shift = true; return 0x36U;
	case '>': *shift = true; return 0x37U;
	case '?': *shift = true; return 0x38U;
	default:  return 0U; /* unmappable */
	}
}

size_t remappr_string_to_steps(const char *s, struct remappr_macro_step *out,
			       size_t cap)
{
	size_t n = 0;
	bool shift_held = false;

	for (const char *p = s; *p != '\0'; p++) {
		bool shift;
		uint8_t usage = remappr_char_to_usage(*p, &shift);

		if (usage == 0U) {
			continue; /* skip an unmappable glyph */
		}
		if (shift != shift_held) {
			if (n >= cap) {
				break;
			}
			out[n++] = (struct remappr_macro_step){
				.op = shift ? REMAPPR_MACRO_PRESS
					    : REMAPPR_MACRO_RELEASE,
				.arg = KMP_LSHIFT_USAGE,
			};
			shift_held = shift;
		}
		if (n >= cap) {
			break;
		}
		out[n++] = (struct remappr_macro_step){
			.op = REMAPPR_MACRO_TAP, .arg = usage};
	}
	if (shift_held && n < cap) {
		out[n++] = (struct remappr_macro_step){
			.op = REMAPPR_MACRO_RELEASE, .arg = KMP_LSHIFT_USAGE};
	}
	return n;
}

/* ---- Composites (§5.5) --------------------------------------------------- */

bool remappr_is_composite(uint8_t type)
{
	return type == REMAPPR_BH_TAP_DANCE || type == REMAPPR_BH_MOD_MORPH ||
	       type == REMAPPR_BH_MACRO;
}

void remappr_build_composites(const struct remappr_comp_def *defs, size_t ndefs,
			      const struct remappr_comp_pools *pools,
			      struct remappr_comp_res *res,
			      uint16_t *out_num_subs, uint16_t *out_num_macros)
{
	uint16_t sub_off = 0, mac_off = 0, step_off = 0;

	for (size_t i = 0; i < ndefs; i++) {
		const struct remappr_comp_def *c = &defs[i];

		/* A composite skipped below (pool full) keeps an empty link — no
		 * subs, an out-of-range macro index the engine refuses — so pass 2
		 * and remappr_fill_composite never follow a stale one. */
		res[i] = (struct remappr_comp_res){
			.ord = c->ord,
			.type = c->type,
			.mods = c->mods,
			.macro_index = UINT16_MAX,
		};

		if (c->type == REMAPPR_BH_MACRO) {
			uint16_t nsteps;

			if (mac_off >= pools->macros_cap) {
				continue; /* DT-sized pool never hits this */
			}
			pools->macros[mac_off].steps = &pools->steps[step_off];
			pools->macros[mac_off].flags = 0;
			if (c->text != NULL) {
				/* &type: expand the literal into TAP steps. */
				nsteps = (uint16_t)remappr_string_to_steps(
					c->text, &pools->steps[step_off],
					pools->steps_cap - step_off);
			} else {
				if (step_off + c->nmusages > pools->steps_cap) {
					continue;
				}
				for (uint8_t j = 0; j < c->nmusages; j++) {
					pools->steps[step_off + j] =
						(struct remappr_macro_step){
							.op = c->mops != NULL
								      ? c->mops[j]
								      : REMAPPR_MACRO_TAP,
							.arg = c->musages[j],
						};
				}
				nsteps = c->nmusages;
			}
			pools->macros[mac_off].num_steps = nsteps;
			res[i].macro_index = mac_off;
			step_off += nsteps;
			mac_off++;
		} else { /* TAP_DANCE / MOD_MORPH -> subs[] */
			if (sub_off + c->nsubs > pools->subs_cap) {
				continue;
			}
			res[i].sub_index = sub_off;
			res[i].sub_count = c->nsubs;
			for (uint8_t j = 0; j < c->nsubs; j++) {
				pools->subs[sub_off + j] =
					remappr_map_action(&c->subs[j]);
			}
			sub_off += c->nsubs;
		}
	}

	/* Pass 2 — nested composites (§5.5): a dance step or morph variant that is
	 * itself a composite (&macro_/&multitap_/&modswap_) gets its pool link
	 * patched now that every composite's res entry exists, so order in @p defs
	 * does not matter. The engine's apply_behavior recurses into it at run time;
	 * authors must not form a cycle. */
	for (size_t i = 0; i < ndefs; i++) {
		if (defs[i].type == REMAPPR_BH_MACRO) {
			continue; /* macro steps are usages, never composites */
		}
		/* res[i].sub_count, not defs[i].nsubs: a composite pass 1 could
		 * not place has no subs to patch (count 0). */
		for (uint8_t j = 0; j < res[i].sub_count; j++) {
			struct remappr_behavior *sb =
				&pools->subs[res[i].sub_index + j];

			if (remappr_is_composite(sb->type)) {
				remappr_fill_composite(sb, defs[i].subs[j].ref_ord,
						       res, ndefs);
			}
		}
	}

	if (out_num_subs != NULL) {
		*out_num_subs = sub_off;
	}
	if (out_num_macros != NULL) {
		*out_num_macros = mac_off;
	}
}

void remappr_fill_composite(struct remappr_behavior *b, uint32_t ord,
			    const struct remappr_comp_res *res, size_t nres)
{
	for (size_t i = 0; i < nres; i++) {
		if (res[i].ord != ord) {
			continue;
		}
		if (b->type == REMAPPR_BH_MACRO) {
			b->tap = res[i].macro_index;
		} else {
			b->sub_index = res[i].sub_index;
			b->sub_count = res[i].sub_count;
			if (b->type == REMAPPR_BH_MOD_MORPH) {
				b->hold = mods_param(res[i].mods);
			}
		}
		return;
	}
}
