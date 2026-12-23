/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception */
/* Link-time list of the node's functions (REMAPPR_NODE_FN_DEFINE). */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_node_fn, Z_LINK_ITERABLE_SUBALIGN)
