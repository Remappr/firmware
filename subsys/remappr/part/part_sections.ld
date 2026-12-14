/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception */
/* Link-time registry of part adapters: a const (ROM) iterable section
 * gathering every REMAPPR_PART_DEFINE() entry. Provides the
 * _remappr_part_list_start / _end symbols subsys/remappr/part walks. */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_part, Z_LINK_ITERABLE_SUBALIGN)
