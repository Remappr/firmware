/* SPDX-License-Identifier: Apache-2.0 */
/* Link-time registry of power-level listeners (REMAPPR_POWER_LISTENER_DEFINE). */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_power_listener, Z_LINK_ITERABLE_SUBALIGN)
