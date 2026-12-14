/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception */
/* Link-time registry for remappr runtime modules: a const (ROM) iterable
 * section gathering every REMAPPR_MODULE_DEFINE() entry. Provides the
 * _remappr_module_list_start / _end symbols the section walker iterates. */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_module, Z_LINK_ITERABLE_SUBALIGN)
