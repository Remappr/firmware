/*
 * Remappr USB device bring-up (usbd / device_next).
 *
 * Adapted from Zephyr's samples/subsys/usb/common/sample_usbd_init.c, trimmed
 * to one self-powered, remote-wakeup-capable device with HS+FS configurations.
 * Shared by the keyboard HID interface and the dongle composite (which differ
 * only in registered classes + the Kconfig product string/PID); later
 * milestones (vendor control IF, CDC-ACM consoles) extend it here.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/usbd.h>

#include <errno.h>

#include <zephyr/sys/atomic.h>
#include <zephyr/usb/usbd.h>

#include <zephyr/logging/log.h>

#if defined(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif
LOG_MODULE_REGISTER(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

/*
 * USB identity is pure Kconfig (universal-config mandate): the development
 * VID default is pid.codes (community open-hardware allocation), PIDs are
 * per-product (keyboard 0x0001, dongle 0x0002). Replace with a project
 * allocation before any public release.
 */
#define REMAPPR_USB_VID CONFIG_REMAPPR_USBD_VID
#define REMAPPR_USB_PID CONFIG_REMAPPR_USBD_PID

USBD_DEVICE_DEFINE(remappr_usbd,
		   DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)),
		   REMAPPR_USB_VID, REMAPPR_USB_PID);

USBD_DESC_LANG_DEFINE(remappr_lang);
USBD_DESC_MANUFACTURER_DEFINE(remappr_mfr, CONFIG_REMAPPR_USBD_MANUFACTURER);
USBD_DESC_PRODUCT_DEFINE(remappr_product, CONFIG_REMAPPR_USBD_PRODUCT);
IF_ENABLED(CONFIG_HWINFO, (USBD_DESC_SERIAL_NUMBER_DEFINE(remappr_sn)));

USBD_DESC_CONFIG_DEFINE(fs_cfg_desc, "FS Configuration");
USBD_DESC_CONFIG_DEFINE(hs_cfg_desc, "HS Configuration");

static const uint8_t attributes = USB_SCD_SELF_POWERED | USB_SCD_REMOTE_WAKEUP;

USBD_CONFIGURATION_DEFINE(remappr_fs_config, attributes,
			  CONFIG_REMAPPR_USBD_MAX_POWER, &fs_cfg_desc);
USBD_CONFIGURATION_DEFINE(remappr_hs_config, attributes,
			  CONFIG_REMAPPR_USBD_MAX_POWER, &hs_cfg_desc);

static int add_descriptors(void)
{
	int err;

	err = usbd_add_descriptor(&remappr_usbd, &remappr_lang);
	if (err) {
		LOG_ERR("Failed to add language descriptor (%d)", err);
		return err;
	}

	err = usbd_add_descriptor(&remappr_usbd, &remappr_mfr);
	if (err) {
		LOG_ERR("Failed to add manufacturer descriptor (%d)", err);
		return err;
	}

	err = usbd_add_descriptor(&remappr_usbd, &remappr_product);
	if (err) {
		LOG_ERR("Failed to add product descriptor (%d)", err);
		return err;
	}

	IF_ENABLED(CONFIG_HWINFO, (
		err = usbd_add_descriptor(&remappr_usbd, &remappr_sn);
		if (err) {
			LOG_ERR("Failed to add serial number descriptor (%d)", err);
			return err;
		}
	))

	return 0;
}

static int register_config(enum usbd_speed speed,
			   struct usbd_config_node *config)
{
	int err;

	err = usbd_add_configuration(&remappr_usbd, speed, config);
	if (err) {
		LOG_ERR("Failed to add %s configuration (%d)",
			speed == USBD_SPEED_HS ? "HS" : "FS", err);
		return err;
	}

	err = usbd_register_all_classes(&remappr_usbd, speed, 1, NULL);
	if (err) {
		LOG_ERR("Failed to register classes (%d)", err);
		return err;
	}

	/* Single-function HID device: class info comes from the interface. */
	usbd_device_set_code_triple(&remappr_usbd, speed, 0, 0, 0);

	return 0;
}

struct usbd_context *remappr_usbd_init_device(usbd_msg_cb_t msg_cb)
{
	int err;

	err = add_descriptors();
	if (err) {
		return NULL;
	}

	if (USBD_SUPPORTS_HIGH_SPEED &&
	    usbd_caps_speed(&remappr_usbd) == USBD_SPEED_HS) {
		err = register_config(USBD_SPEED_HS, &remappr_hs_config);
		if (err) {
			return NULL;
		}
	}

	err = register_config(USBD_SPEED_FS, &remappr_fs_config);
	if (err) {
		return NULL;
	}

	usbd_self_powered(&remappr_usbd, attributes & USB_SCD_SELF_POWERED);

	if (msg_cb != NULL) {
		err = usbd_msg_register_cb(&remappr_usbd, msg_cb);
		if (err) {
			LOG_ERR("Failed to register message callback (%d)", err);
			return NULL;
		}
	}

	err = usbd_init(&remappr_usbd);
	if (err) {
		LOG_ERR("Failed to initialize USB device (%d)", err);
		return NULL;
	}

	return &remappr_usbd;
}

/* No-host latch. A controller with no VBUS sensing (STM32 OTG on the Nucleo)
 * never reports a cable pull as VBUS_REMOVED — the bus just goes idle and the
 * only signal is SUSPEND, while every interface stays "configured". One that
 * does sense VBUS (nRF52840) reports VBUS_REMOVED, but its interfaces stay
 * "ready" too: a joystick pulled from USB kept submitting there and never fell
 * back to the dongle. A submit then never completes (a blocking one never
 * returns), so each HID interface's ready() consults this and reads false
 * until RESUME / RESET. */
static atomic_t bus_suspended;
/* Uptime (ms, never 0) of the remote-wakeup request made during this suspend;
 * 0 = none yet. */
static atomic_t wake_at_ms;
#if defined(CONFIG_REMAPPR_CLUSTER)
/* A host set a configuration (cleared by RESET / VBUS_REMOVED): §5.2 USB rule. */
static atomic_t host_configured;
#endif

static void usbd_msg_cb(struct usbd_context *const ctx,
			const struct usbd_msg *const msg)
{
	LOG_DBG("USBD message: %s", usbd_msg_type_string(msg->type));
#if defined(CONFIG_REMAPPR_CLUSTER)
	const bool was_attached = remappr_usbd_host_attached();
#endif

	switch (msg->type) {
	case USBD_MSG_SUSPEND:
	case USBD_MSG_VBUS_REMOVED:
		atomic_set(&bus_suspended, 1);
		break;
	case USBD_MSG_RESUME:
	case USBD_MSG_RESET:
		atomic_set(&bus_suspended, 0);
		atomic_set(&wake_at_ms, 0);
		break;
	default:
		break;
	}
#if defined(CONFIG_REMAPPR_CLUSTER)
	if (msg->type == USBD_MSG_CONFIGURATION) {
		atomic_set(&host_configured, msg->status != 0);
	} else if (msg->type == USBD_MSG_RESET || msg->type == USBD_MSG_VBUS_REMOVED) {
		atomic_set(&host_configured, 0);
	}
	/* Only a real change: a port with no VBUS sense can report a spurious
	 * suspend every few ms with no host on it. */
	if (remappr_usbd_host_attached() != was_attached) {
		remappr_cluster_on_usb_change();
	}
#endif

	if (!usbd_can_detect_vbus(ctx)) {
		return;
	}

	if (msg->type == USBD_MSG_VBUS_READY) {
		if (usbd_enable(ctx)) {
			LOG_ERR("Failed to enable device on VBUS ready");
		}
	} else if (msg->type == USBD_MSG_VBUS_REMOVED) {
		if (usbd_disable(ctx)) {
			LOG_ERR("Failed to disable device on VBUS removed");
		}
	}
#if defined(CONFIG_REMAPPR_POWER)
	/* VBUS = external power: a device on USB power never sleeps. */
	if (msg->type == USBD_MSG_VBUS_READY || msg->type == USBD_MSG_VBUS_REMOVED) {
		remappr_power_svc_set_external(msg->type == USBD_MSG_VBUS_READY);
	}
#endif
}

int remappr_usbd_start(void)
{
	struct usbd_context *ctx = remappr_usbd_init_device(usbd_msg_cb);
	int err;

	if (ctx == NULL) {
		return -ENODEV;
	}

	/* A VBUS-aware controller is enabled from usbd_msg_cb on VBUS ready. */
	if (!usbd_can_detect_vbus(ctx)) {
		err = usbd_enable(ctx);
		if (err) {
			LOG_ERR("Failed to enable USB device (%d)", err);
			return err;
		}
	}
	return 0;
}

bool remappr_usbd_suspended(void)
{
	return atomic_get(&bus_suspended) != 0;
}

static uint32_t wake_now_ms(void)
{
	uint32_t t = k_uptime_get_32();

	return (t != 0U) ? t : 1U;
}

bool remappr_usbd_reachable(void)
{
	if (atomic_get(&bus_suspended) == 0) {
		return true;
	}
	if (!remappr_usbd.status.rwup) {
		return false; /* host did not arm remote wakeup: it can't be woken */
	}

	const uint32_t t = (uint32_t)atomic_get(&wake_at_ms);

	return t == 0U || (k_uptime_get_32() - t) < CONFIG_REMAPPR_USBD_WAKEUP_WAIT_MS;
}

int remappr_usbd_wakeup(void)
{
	if (atomic_get(&bus_suspended) == 0) {
		return 0;
	}
	if (!atomic_cas(&wake_at_ms, 0, (atomic_val_t)wake_now_ms())) {
		return -EINPROGRESS; /* already asked during this suspend */
	}

	int err = usbd_wakeup_request(&remappr_usbd);

	if (err != 0) {
		/* Not wakeable after all: expire the wait so input falls through. */
		atomic_set(&wake_at_ms, (atomic_val_t)(wake_now_ms() -
						       CONFIG_REMAPPR_USBD_WAKEUP_WAIT_MS));
		LOG_INF("Remote wakeup refused (%d)", err);
		return err;
	}
	LOG_INF("Remote wakeup requested");
	return -EINPROGRESS;
}

int remappr_usbd_hid_get_report_nop(const struct device *dev, uint8_t type,
				    uint8_t id, uint16_t len, uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);
	return 0;
}

void remappr_usbd_hid_set_idle_nop(const struct device *dev, uint8_t id,
				   uint32_t duration)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(duration);
}

uint32_t remappr_usbd_hid_get_idle_nop(const struct device *dev, uint8_t id)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	return 0;
}

int remappr_usbd_reenumerate(void)
{
	/* Reserved seam (§11/§29, Phase D): a personality change that alters the
	 * composite descriptor must trigger save-config -> controlled
	 * re-enumerate/reboot, not a live hot-swap. The descriptor-set-per-
	 * personality rebuild + the new interfaces (joystick/gamepad, the
	 * mouse-composite) are deferred, so this is a no-op for now. */
	LOG_WRN("USB re-enumeration on personality change not yet implemented");
	return -ENOSYS;
}

#if defined(CONFIG_REMAPPR_CLUSTER)
bool remappr_usbd_host_attached(void)
{
	return atomic_get(&host_configured) != 0 && atomic_get(&bus_suspended) == 0;
}
#endif
