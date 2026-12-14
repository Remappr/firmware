/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception */
/* The power-off plan's room (remappr/off_wake_room.h): every
 * REMAPPR_OFF_WAKE_ROOM() reservation, gathered into one array per kind.
 * In .noinit: the plan writes each slot before it reads it, so the room
 * costs no flash for an initial image and nothing at boot. Each array starts
 * aligned past any element's alignment, so its start symbol is its first
 * element. */

#include <zephyr/linker/iterable_sections.h>

. = ALIGN(8);
Z_LINK_ITERABLE(remappr_off_ref)
. = ALIGN(8);
Z_LINK_ITERABLE(remappr_off_input)
. = ALIGN(8);
Z_LINK_ITERABLE(remappr_off_ok)
. = ALIGN(8);
Z_LINK_ITERABLE(remappr_off_pin)
. = ALIGN(8);
Z_LINK_ITERABLE(remappr_off_spec)
