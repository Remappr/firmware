/*
 * Remappr OTA service (§7/§22, M11b) — acts on the downstream BOOTLOADER_COMMAND
 * verb over the node-bus CONTROL plane. See subsys/remappr/ota/include/remappr/ota_svc.h.
 *
 * The decode/flood/schedule logic is portable; the board-specific actions
 * (clearing HID state, writing the retention register, rebooting, confirming
 * the image) are injected via remappr_ota_svc_ops, so this is native_sim-tested
 * with mock ops and a node wires real ones.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/ota_svc.h>
#include <remappr/ota.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>

LOG_MODULE_REGISTER(remappr_ota, CONFIG_REMAPPR_OTA_SVC_LOG_LEVEL);

static struct k_spinlock ota_lock;
static const struct remappr_ota_svc_ops *ota_ops;
static void *ota_ops_user;

/* Pending DFU entry, latched between the command and the coordinated reboot. */
static struct k_work_delayable ota_dfu_dwork;
static uint8_t ota_dfu_image;
static uint8_t ota_dfu_flags;
static bool    ota_dfu_pending;
static bool    ota_inited;

/* ---- coordinated DFU entry ----------------------------------------------- */

static void ota_dfu_work(struct k_work *w)
{
	const struct remappr_ota_svc_ops *ops;
	void *user;
	uint8_t image, flags;

	ARG_UNUSED(w);

	K_SPINLOCK(&ota_lock) {
		ops = ota_ops;
		user = ota_ops_user;
		image = ota_dfu_image;
		flags = ota_dfu_flags;
		ota_dfu_pending = false;
	}

	if (ops != NULL && ops->enter_dfu != NULL) {
		LOG_INF("Entering DFU (image %u, flags 0x%02x)", image, flags);
		ops->enter_dfu(image, flags, user); /* no return on real HW */
	} else {
		LOG_WRN("DFU entry requested but no enter_dfu hook — staying up");
	}
}

/* ---- BOOTLOADER_COMMAND control-verb sink (§7) --------------------------- */

static void ota_on_enter_dfu(const struct remappr_bootloader_command *c)
{
	const struct remappr_ota_svc_ops *ops;
	void *user;

	K_SPINLOCK(&ota_lock) {
		ops = ota_ops;
		user = ota_ops_user;
		ota_dfu_image = c->image;
		ota_dfu_flags = c->flags;
		ota_dfu_pending = true;
	}

	/* Release every held key before the image swaps (rule #7). */
	if (ops != NULL && ops->prepare != NULL) {
		ops->prepare(user);
	}

	/* Coordinated reboot window: every cluster node fires after the same
	 * delay relative to its receipt of the flooded command. */
	k_work_reschedule(&ota_dfu_dwork, K_MSEC(c->delay_ms));
}

static void ota_on_control(const struct remappr_ctrl_header *h,
			   const uint8_t *payload, void *user)
{
	struct remappr_bootloader_command c;

	ARG_UNUSED(user);

	/* Registered for REMAPPR_PKT_BOOTLOADER_COMMAND only; guard the shape. */
	if (payload == NULL || h->len != REMAPPR_BOOTLOADER_COMMAND_LEN) {
		return;
	}
	if (remappr_bootloader_command_decode(payload, &c) != 0) {
		LOG_DBG("BOOTLOADER_COMMAND decode rejected (unknown command?)");
		return;
	}

	switch (c.command) {
	case REMAPPR_BL_ENTER_DFU:
		ota_on_enter_dfu(&c);
		break;
	case REMAPPR_BL_ABORT:
		K_SPINLOCK(&ota_lock) {
			ota_dfu_pending = false;
		}
		(void)k_work_cancel_delayable(&ota_dfu_dwork);
		LOG_INF("DFU entry aborted");
		break;
	case REMAPPR_BL_CONFIRM: {
		const struct remappr_ota_svc_ops *ops;
		void *u;

		K_SPINLOCK(&ota_lock) {
			ops = ota_ops;
			u = ota_ops_user;
		}
		if (ops != NULL && ops->confirm_image != NULL) {
			LOG_INF("Confirming running image");
			ops->confirm_image(u);
		}
		break;
	}
	case REMAPPR_BL_NONE:
	default:
		break;
	}
}

/* ---- public API ---------------------------------------------------------- */

void remappr_ota_svc_set_ops(const struct remappr_ota_svc_ops *ops, void *user)
{
	K_SPINLOCK(&ota_lock) {
		ota_ops = ops;
		ota_ops_user = user;
	}
}

int remappr_ota_command(const struct remappr_bootloader_command *c)
{
	uint8_t body[REMAPPR_BOOTLOADER_COMMAND_LEN];
	int n;

	if (c == NULL || c->command >= REMAPPR_BL_COMMAND_COUNT) {
		return -EINVAL;
	}
	n = remappr_bootloader_command_encode(c, body);
	if (n < 0) {
		return n;
	}
	/* Flood it; send_control self-applies via our own sink. */
	return remappr_node_bus_send_control(REMAPPR_PKT_BOOTLOADER_COMMAND,
					     REMAPPR_CTRL_BROADCAST, body,
					     REMAPPR_BOOTLOADER_COMMAND_LEN);
}

bool remappr_ota_svc_dfu_pending(void)
{
	bool pending;

	K_SPINLOCK(&ota_lock) {
		pending = ota_dfu_pending;
	}
	return pending;
}

int remappr_ota_svc_init(void)
{
	if (ota_inited) {
		return 0;
	}
	k_work_init_delayable(&ota_dfu_dwork, ota_dfu_work);
	(void)remappr_node_bus_add_control_handler(REMAPPR_PKT_BOOTLOADER_COMMAND,
						   ota_on_control, NULL);
	ota_inited = true;
	LOG_INF("OTA service up (BOOTLOADER_COMMAND handler registered)");
	return 0;
}
