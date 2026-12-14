/*
 * Remappr unified boot path (§5/§29, Phase D). Orders the fixed infrastructure
 * phases (caps validate -> role resolve -> module enable/disable) around the
 * app's supplied steps (HAL, config load, pipelines, transports). See
 * <remappr/boot.h> for the contract.
 *
 * Infra phases are fail-open: a missing or rejected config falls back to a safe
 * default and boot continues, so a node always comes up minimally alive. The
 * app's HAL / pipeline / transport hooks are fatal on error.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/boot.h>
#include <remappr/role_mgr.h>
#ifdef CONFIG_REMAPPR_MODULE_MGR
#include <remappr/module_mgr.h>
#endif
#include <remappr/config_blob.h>
#include <remappr/capabilities.h>
#ifdef CONFIG_REMAPPR_SAFE_MODE_SVC
#include <remappr/safe_mode.h>
#endif

#include <errno.h>
#include <string.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_boot, CONFIG_REMAPPR_BOOT_LOG_LEVEL);

int remappr_boot_run(const struct remappr_boot_ops *ops,
		     struct remappr_boot_state *out_state)
{
	struct remappr_boot_state st;
	const uint8_t *blob = NULL;
	size_t blen = 0U;
	int ret = 0;
	int rc;

	if (ops == NULL) {
		return -EINVAL;
	}

	memset(&st, 0, sizeof(st));
	st.declared = REMAPPR_PERSONALITY_UNKNOWN;

	/* 1. HAL bring-up (critical). */
	st.reached = REMAPPR_BOOT_PHASE_HAL;
	if (ops->hal_init != NULL) {
		ret = ops->hal_init();
		if (ret != 0) {
			LOG_ERR("HAL init failed (%d)", ret);
			goto out;
		}
	}

#ifdef CONFIG_REMAPPR_SAFE_MODE_SVC
	/* 1b. Safe-mode boot counter (§G): count this boot attempt and decide
	 * whether too many un-confirmed boots — or a latched forced request — should
	 * bring the device up in recovery instead of honoring the stored config. Run
	 * right after HAL so retained RAM is readable and the verdict is ready before
	 * the role decision. The app confirms a good boot later (mark_good). */
	if (ops->safe_mode_backend != NULL) {
		st.safe_mode = (remappr_safe_mode_boot_begin(
					ops->safe_mode_backend,
					CONFIG_REMAPPR_SAFE_MODE_THRESHOLD) ==
				REMAPPR_SAFE_BOOT_RECOVERY);
		if (st.safe_mode) {
			LOG_WRN("Safe mode tripped; booting recovery personality");
		}
	}
#endif

	/* 2. Board capabilities. */
	st.reached = REMAPPR_BOOT_PHASE_CAPS;
	if (ops->board_caps != NULL) {
		const struct remappr_capabilities *caps = ops->board_caps();

		if (caps != NULL) {
			st.board = *caps;
		}
	}

	/* 3. Load the active config blob. */
	st.reached = REMAPPR_BOOT_PHASE_CONFIG_LOAD;
	if (ops->config_load != NULL && ops->config_load(&blob, &blen) == 0 &&
	    blob != NULL && blen > 0U) {
		st.config_present = true;
	}

	/* 4. Caps-aware structural validation (§21 gate). */
	st.reached = REMAPPR_BOOT_PHASE_CONFIG_VALIDATE;
	if (st.config_present) {
		/* What a config may bind: the board's own hardware, plus what the
		 * image binds on other cluster members. */
		const struct remappr_capabilities bindable = {
			.bits = st.board.bits | ops->config_extra_caps,
		};

		rc = remappr_caps_validate_blob(blob, blen, &bindable, NULL);
		st.config_valid = (rc == REMAPPR_CONFIG_OK);
		if (!st.config_valid) {
			LOG_WRN("Stored config rejected (%d); using defaults", rc);
		}
	}

	/* 5. Resolve role/personality, then 6. enable/disable modules. The declared
	 * personality comes from a valid config only. An image without runtime
	 * modules (no module manager built) resolves the role and stops there. */
	st.reached = REMAPPR_BOOT_PHASE_ROLE;
#ifdef CONFIG_REMAPPR_SAFE_MODE_SVC
	if (st.safe_mode) {
		/* Recovery overrides the stored config's identity entirely: a NODE
		 * running only the always-on core (control_usb + config_store) so a host
		 * can re-flash. The app reads st.safe_mode to load the safe blob. */
		st.declared = REMAPPR_PERSONALITY_RECOVERY;
	} else
#endif
	if (st.config_valid) {
		(void)remappr_config_decode_personality(blob, blen, &st.declared);
	}
	/* Fall back to the app's baseline identity when config declares none. */
	if (st.declared == REMAPPR_PERSONALITY_UNKNOWN) {
		st.declared = ops->default_personality;
	}
	const struct remappr_role_input in = {
		.board = st.board,
		.declared = st.declared,
	};

	/* out is always written (a safe default on failure), so modules still run:
	 * with an empty request mask only the always-on ones start. */
	(void)remappr_role_resolve(&in, &st.role);
	st.reached = REMAPPR_BOOT_PHASE_MODULES;
#ifdef CONFIG_REMAPPR_MODULE_MGR
	rc = remappr_module_mgr_run(&st.board, st.role.enabled_modules);
	if (rc != 0) {
		LOG_WRN("Module enable/disable reported (%d)", rc);
	}
#endif
	if (st.role.fallback) {
		LOG_WRN("Role fell back to safe default (personality unsupported)");
	}
	LOG_INF("Boot resolved role=%d personality=%d modules=0x%08x",
		(int)st.role.role, (int)st.role.personality,
		st.role.enabled_modules);

	/* 7. Start the input/behavior/report pipeline (critical). */
	st.reached = REMAPPR_BOOT_PHASE_PIPELINES;
	if (ops->pipelines_start != NULL) {
		ret = ops->pipelines_start(&st.role);
		if (ret != 0) {
			LOG_ERR("Pipelines start failed (%d)", ret);
			goto out;
		}
	}

	/* 8. Start control + output transports (critical). */
	st.reached = REMAPPR_BOOT_PHASE_TRANSPORTS;
	if (ops->transports_start != NULL) {
		ret = ops->transports_start(&st.role);
		if (ret != 0) {
			LOG_ERR("Transports start failed (%d)", ret);
			goto out;
		}
	}

	st.reached = REMAPPR_BOOT_PHASE_DONE;

out:
	if (out_state != NULL) {
		*out_state = st;
	}
	return ret;
}
