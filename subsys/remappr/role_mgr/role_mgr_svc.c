/*
 * Remappr role manager glue — resolve a declared personality against the board's
 * capabilities, then drive the link-time module registry (§5/§29, Phase D).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/role_mgr_svc.h>
#include <remappr/module_mgr.h>
#include <remappr/board_caps.h>

int remappr_role_mgr_apply(const struct remappr_capabilities *board,
			   enum remappr_personality declared,
			   uint32_t requested_modules,
			   struct remappr_role_output *out)
{
	struct remappr_role_input in = {
		.board             = *board,
		.declared          = declared,
		.requested_modules = requested_modules,
	};

	/* out is always populated (safe default on a resolution failure), so the
	 * module manager still runs — with an empty request mask it brings up only
	 * the always-on modules, keeping a minimal-but-alive image. */
	(void)remappr_role_resolve(&in, out);

	return remappr_module_mgr_run(board, out->enabled_modules);
}

int remappr_modules_start(enum remappr_personality personality)
{
	const struct remappr_capabilities board = {.bits = remappr_caps_runtime()};
	struct remappr_role_output out;

	return remappr_role_mgr_apply(&board, personality, 0U, &out);
}
