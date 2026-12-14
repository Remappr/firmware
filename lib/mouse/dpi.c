/*
 * Remappr mouse — DPI stages and sniper (docs/plans/input-layout-joystick-plan.md
 * §3): what the DEVICE actions on a mouse button do to the DPI. Pure C, no
 * Zephyr; see lib/mouse/include/remappr/mouse.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — DEVICE action codes map to per-code handlers in a const table indexed by the code

#include <string.h>

#include <remappr/action.h> /* enum remappr_device_action */
#include <remappr/mouse.h>

void remappr_mouse_dpi_init(struct remappr_mouse_dpi *d, const uint16_t *stages,
			    uint8_t count, uint8_t stage)
{
	memset(d, 0, sizeof(*d));
	d->count = (count > REMAPPR_MOUSE_DPI_STAGES_MAX)
			   ? (uint8_t)REMAPPR_MOUSE_DPI_STAGES_MAX
			   : count;
	if (d->count == 0U) {
		return;
	}
	memcpy(d->stages, stages, d->count * sizeof(d->stages[0]));
	d->stage = (stage < d->count) ? stage : 0U;
}

uint16_t remappr_mouse_dpi_in_force(const struct remappr_mouse_dpi *d,
				    uint16_t base)
{
	if (d->sniper != 0U) {
		return d->sniper;
	}
	return (d->chosen != 0U) ? d->chosen : base;
}

void remappr_mouse_dpi_forget(struct remappr_mouse_dpi *d)
{
	d->chosen = 0U;
}

/* Choose stage @p stage. False when there are no stages to choose from. */
static bool to_stage(struct remappr_mouse_dpi *d, uint8_t stage)
{
	if (d->count == 0U) {
		return false;
	}
	d->stage = stage;
	d->chosen = d->stages[stage];
	return true;
}

static bool dpi_cycle(struct remappr_mouse_dpi *d, uint16_t value)
{
	(void)value;
	return to_stage(d, (d->count == 0U) ? 0U : (uint8_t)((d->stage + 1U) % d->count));
}

static bool dpi_up(struct remappr_mouse_dpi *d, uint16_t value)
{
	(void)value;
	return to_stage(d, (d->stage + 1U < d->count) ? (uint8_t)(d->stage + 1U)
						      : d->stage);
}

static bool dpi_down(struct remappr_mouse_dpi *d, uint16_t value)
{
	(void)value;
	return to_stage(d, (d->stage > 0U) ? (uint8_t)(d->stage - 1U) : 0U);
}

static bool dpi_set(struct remappr_mouse_dpi *d, uint16_t value)
{
	if (value == 0U) {
		return false;
	}
	d->chosen = value;
	return true;
}

static bool sniper_on(struct remappr_mouse_dpi *d, uint16_t value)
{
	if (value == 0U) {
		return false;
	}
	d->sniper = value;
	return true;
}

typedef bool (*dpi_press_fn)(struct remappr_mouse_dpi *d, uint16_t value);

/* What a press does, by action code. */
static const dpi_press_fn on_press[] = {
	[REMAPPR_DEV_DPI_CYCLE] = dpi_cycle,
	[REMAPPR_DEV_DPI_UP] = dpi_up,
	[REMAPPR_DEV_DPI_DOWN] = dpi_down,
	[REMAPPR_DEV_DPI_SET] = dpi_set,
	[REMAPPR_DEV_SNIPER] = sniper_on,
};

bool remappr_mouse_dpi_action(struct remappr_mouse_dpi *d, uint8_t action,
			      uint16_t value, bool pressed)
{
	if (!pressed) {
		/* Only the sniper is held; everything else acted on the press. */
		if (action != REMAPPR_DEV_SNIPER || d->sniper == 0U) {
			return false;
		}
		d->sniper = 0U;
		return true;
	}
	if (action >= sizeof(on_press) / sizeof(on_press[0]) ||
	    on_press[action] == NULL) {
		return false;
	}
	return on_press[action](d, value);
}
