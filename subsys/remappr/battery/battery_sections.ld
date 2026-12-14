/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception */
/* Link-time registry of battery listeners (REMAPPR_BATTERY_LISTENER_DEFINE). */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_battery_listener, Z_LINK_ITERABLE_SUBALIGN)
