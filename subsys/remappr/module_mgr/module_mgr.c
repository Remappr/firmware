/*
 * Remappr module manager glue — walks the link-time module section and drives it
 * through the pure manager logic (§5/§7).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/module_mgr.h>

/* Bounds of the iterable section registered by zephyr_iterable_section() in this
 * module's CMakeLists. Entries are const (flash). */
extern const struct remappr_module _remappr_module_list_start[];
extern const struct remappr_module _remappr_module_list_end[];

size_t remappr_module_mgr_count(void)
{
	return (size_t)(_remappr_module_list_end - _remappr_module_list_start);
}

int remappr_module_mgr_run(const struct remappr_capabilities *board, uint32_t requested)
{
	return remappr_module_apply_array(_remappr_module_list_start, remappr_module_mgr_count(),
					  board, requested);
}
