/*
 * Diagnostics collector link/compile guard (§20, Phase H regression). Exercises
 * remappr_diagnostics_collect() under the awkward CONFIG combos that once broke
 * the link (see testcase.yaml): THREAD_STACK_INFO without INIT_STACKS (the
 * kernel guards z_impl_k_thread_stack_space_get on BOTH), and the stack block
 * compiled without RESOURCE_BUDGET (clamp16 must still be defined). The body is
 * trivial — the value is that collect.c builds and links in these combos.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/diagnostics_svc.h>
#include <remappr/diagnostics.h>
#include <zephyr/ztest.h>
#include <zephyr/kernel.h>

ZTEST(diag_collect_link, test_collect_links)
{
	struct remappr_diag_sources src = {.watch_thread = k_current_get()};
	struct remappr_diagnostics out;

	remappr_diagnostics_collect(&src, &out);
	/* No source for role/version, so those stay zero/invalid. */
	zassert_false(out.budget_valid);
}

ZTEST_SUITE(diag_collect_link, NULL, NULL, NULL, NULL, NULL);
