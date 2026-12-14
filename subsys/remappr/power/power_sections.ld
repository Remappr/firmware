/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception */
/* Link-time registry of power-level listeners (REMAPPR_POWER_LISTENER_DEFINE). */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_power_listener, Z_LINK_ITERABLE_SUBALIGN)
ITERABLE_SECTION_ROM(remappr_power_quiet_input, Z_LINK_ITERABLE_SUBALIGN)
