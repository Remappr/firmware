/*
 * Remappr module manager — link-time registration + section walker (§5/§7).
 *
 * The Zephyr-aware companion to <remappr/module.h>: modules self-register into
 * an iterable section (in flash, zero RAM for the registry), and
 * remappr_module_mgr_run() walks them. The decision/drive logic itself is the
 * pure remappr_module_apply_array() from <remappr/module.h>.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_MODULE_MGR_H_
#define REMAPPR_MODULE_MGR_H_

#include <zephyr/sys/iterable_sections.h>

#include <remappr/module.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Register a runtime module. Place at file scope in a glue source file, e.g.:
 *
 *     REMAPPR_MODULE_DEFINE(rgb_led_module,
 *             .name = "rgb_led",
 *             .required_caps = REMAPPR_CAP_RGB,
 *             .request_bits = REMAPPR_CAP_RGB,
 *             .init = rgb_led_module_init,
 *             .start = rgb_led_module_start);
 *
 * The entry is const (stored in flash) and kept by the linker.
 */
#define REMAPPR_MODULE_DEFINE(_name, ...)                                                           \
	static const STRUCT_SECTION_ITERABLE(remappr_module, _name) = {__VA_ARGS__}

/**
 * Run every registered module against the board's capabilities and the requested
 * mask: init+start the enabled ones, stop the rest.
 *
 * @return 0, or the first negative result from a module init/start.
 */
int remappr_module_mgr_run(const struct remappr_capabilities *board, uint32_t requested);

/** Number of registered modules (for diagnostics). */
size_t remappr_module_mgr_count(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_MODULE_MGR_H_ */
