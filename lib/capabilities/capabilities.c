/*
 * Remappr capability registry — pure model helpers (§4).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/capabilities.h>

bool remappr_caps_satisfies(const struct remappr_capabilities *board,
			    const struct remappr_capabilities *required)
{
	return remappr_caps_has(board, required->bits);
}

uint32_t remappr_caps_missing(const struct remappr_capabilities *board,
			      const struct remappr_capabilities *required)
{
	return required->bits & ~board->bits;
}
