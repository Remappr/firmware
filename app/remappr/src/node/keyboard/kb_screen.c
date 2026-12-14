// Pattern check: no GoF pattern (-) — rejected — registers one value source (the active layer) with the screen service and kicks a redraw when it changes.
/*
 * keyboard_node screens: the active layer as a value a display page can show
 * (display part design §3.1, REMAPPR_SCREEN_SRC_ACTIVE_LAYER).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_SCREEN) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h>
#include <remappr/screen_svc.h>

static int layer_read(uint8_t id, struct remappr_screen_value *v)
{
	ARG_UNUSED(id);
	v->num = remappr_engine_active_layer(&engine);
	return 0;
}

REMAPPR_SCREEN_SOURCE_DEFINE(kb_layer_screen, REMAPPR_SCREEN_SRC_ACTIVE_LAYER,
			     REMAPPR_SCREEN_SRC_ACTIVE_LAYER, layer_read);

void kb_screen_follow(void)
{
	static uint8_t last = 0xFFU;
	const uint8_t al = remappr_engine_active_layer(&engine);

	if (al != last) {
		last = al;
		remappr_screen_changed();
	}
}

#endif
