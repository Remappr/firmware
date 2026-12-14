/*
 * Remappr module manager — pure selection + drive logic (§5/§7).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/module.h>

bool remappr_module_enabled(const struct remappr_module *m,
			    const struct remappr_capabilities *board, uint32_t requested)
{
	if (!remappr_caps_has(board, m->required_caps)) {
		return false;
	}
	if (m->request_bits == 0u) {
		return true; /* core/default-on once its hardware is present */
	}
	return (requested & m->request_bits) == m->request_bits;
}

/* Start an enabled module (init, then start) or stop a disabled one. */
static int drive(const struct remappr_module *m, const struct remappr_capabilities *board,
		 uint32_t requested)
{
	int rc = 0;

	if (!remappr_module_enabled(m, board, requested)) {
		if (m->stop != NULL) {
			m->stop();
		}
		return 0;
	}
	if (m->init != NULL) {
		rc = m->init();
	}
	if (rc == 0 && m->start != NULL) {
		rc = m->start();
	}
	return rc;
}

/* The class a module starts in; one above P6 runs with P6. */
static uint8_t start_class(const struct remappr_module *m)
{
	return (m->priority_class < REMAPPR_MODULE_CLASSES) ? m->priority_class
							  : (uint8_t)(REMAPPR_MODULE_CLASSES - 1U);
}

int remappr_module_apply_array(const struct remappr_module *mods, size_t count,
			       const struct remappr_capabilities *board, uint32_t requested)
{
	int first_err = 0;

	for (uint8_t cls = 0; cls < REMAPPR_MODULE_CLASSES; cls++) {
		for (size_t i = 0; i < count; i++) {
			if (start_class(&mods[i]) != cls) {
				continue;
			}
			int rc = drive(&mods[i], board, requested);

			if (rc != 0 && first_err == 0) {
				first_err = rc;
			}
		}
	}

	return first_err;
}
