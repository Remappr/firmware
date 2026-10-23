/* SPDX-License-Identifier: Apache-2.0 */
/* Link-time registry of battery listeners (REMAPPR_BATTERY_LISTENER_DEFINE). */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_battery_listener, Z_LINK_ITERABLE_SUBALIGN)
