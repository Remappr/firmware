/*
 * Remappr module manager — pure selection + drive logic (§5/§7).
 *
 * SPDX-License-Identifier: Apache-2.0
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

int remappr_module_apply_array(const struct remappr_module *mods, size_t count,
			       const struct remappr_capabilities *board, uint32_t requested)
{
	int first_err = 0;

	for (size_t i = 0; i < count; i++) {
		const struct remappr_module *m = &mods[i];

		if (remappr_module_enabled(m, board, requested)) {
			int rc = 0;

			if (m->init != NULL) {
				rc = m->init();
			}
			if (rc == 0 && m->start != NULL) {
				rc = m->start();
			}
			if (rc != 0 && first_err == 0) {
				first_err = rc;
			}
		} else if (m->stop != NULL) {
			m->stop();
		}
	}

	return first_err;
}
