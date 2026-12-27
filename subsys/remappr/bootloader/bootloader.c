/*
 * Remappr firmware update routes (see remappr/bootloader.h): the board's
 * remappr,fw-update node lists remappr,fw-route nodes; each says how the
 * running image reboots into that bootloader (a retained marker, a pin wired to
 * RESET, a jump to a ROM bootloader) and how a person gets there by hand.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/drivers/retained_mem.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>
#if defined(CONFIG_SOC_SERIES_NRF52)
#include <soc.h> /* NRF_FICR: the stick's bootloader serial */
#endif

#if __has_include(<app_version.h>)
#include <app_version.h>
#else /* a test build without a VERSION file */
#define APP_VERSION_MAJOR 0
#define APP_VERSION_MINOR 0
#define APP_PATCHLEVEL    0
#endif

#include <remappr/bootloader.h>
#include <remappr/config_blob.h> /* TBL_UPDATE */
#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
#include <remappr/config_consumer.h>
#endif
#if defined(CONFIG_REMAPPR_RADIO_SPI)
#include <remappr/radio.h> /* the coprocessor's version */
#endif

LOG_MODULE_REGISTER(remappr_bootloader, CONFIG_REMAPPR_BOOTLOADER_LOG_LEVEL);

#define FWU_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_fw_update)

/* ---- the route table, from devicetree ------------------------------------ */

struct route {
	const struct device *marker_mem; /* NULL: no marker */
	uint32_t marker_offset;
	uint8_t marker_value;
	struct gpio_dt_spec reset_pin; /* .port NULL: none */
	uint32_t rom_jump;             /* 0: none */
	uint8_t usb_serial;            /* usb-serial enum index + 1; 0: none */
	struct remappr_fw_route_info info;
};

#define ROUTE_HAS_MARKER(n)  DT_NODE_HAS_PROP(n, entry_retained_mem)
#define ROUTE_HAS_RESET(n)   DT_NODE_HAS_PROP(n, entry_reset_gpios)
#define ROUTE_HAS_JUMP(n)    DT_NODE_HAS_PROP(n, entry_rom_jump)
#define ROUTE_SOFTWARE(n)    (ROUTE_HAS_MARKER(n) || ROUTE_HAS_RESET(n))

#define ROUTE_CHECKS(n)                                                                    \
	BUILD_ASSERT(DT_NODE_HAS_STATUS_OKAY(n),                                           \
		     "remappr,fw-update lists a route that is not enabled");               \
	BUILD_ASSERT(!ROUTE_HAS_MARKER(n) || DT_NODE_HAS_PROP(n, entry_value),             \
		     "remappr,fw-route: entry-retained-mem needs entry-value");            \
	BUILD_ASSERT(!ROUTE_HAS_JUMP(n) || ROUTE_HAS_MARKER(n),                            \
		     "remappr,fw-route: entry-rom-jump needs entry-retained-mem");

#define ROUTE_INIT(n)                                                                      \
	{                                                                                  \
		.marker_mem = COND_CODE_1(ROUTE_HAS_MARKER(n),                             \
			(DEVICE_DT_GET(DT_PHANDLE(n, entry_retained_mem))), (NULL)),       \
		.marker_offset = DT_PROP(n, entry_offset),                                 \
		.marker_value = DT_PROP_OR(n, entry_value, 0),                             \
		.reset_pin = GPIO_DT_SPEC_GET_OR(n, entry_reset_gpios, {0}),               \
		.rom_jump = DT_PROP_OR(n, entry_rom_jump, 0),                              \
		.usb_serial = COND_CODE_1(DT_NODE_HAS_PROP(n, usb_serial),                 \
			(DT_ENUM_IDX(n, usb_serial) + 1U), (0U)),                          \
		.info = {                                                                  \
			.kind = DT_ENUM_IDX(n, kind) + 1U,                                 \
			.flags = (ROUTE_SOFTWARE(n) ? REMAPPR_FW_ROUTE_F_SOFTWARE : 0U) |  \
				 (DT_NODE_HAS_PROP(n, manual_entry)                        \
					  ? REMAPPR_FW_ROUTE_F_MANUAL : 0U) |              \
				 (DT_NODE_HAS_PROP(n, usb_id) ? REMAPPR_FW_ROUTE_F_USB_ID  \
							       : 0U) |                     \
				 (DT_PROP(n, image_checked) ? REMAPPR_FW_ROUTE_F_CHECKED   \
							    : 0U),                         \
			.manual = COND_CODE_1(DT_NODE_HAS_PROP(n, manual_entry),           \
				(DT_ENUM_IDX(n, manual_entry) + 1U), (0U)),                \
			.vid = COND_CODE_1(DT_NODE_HAS_PROP(n, usb_id),                    \
				(DT_PROP_BY_IDX(n, usb_id, 0)), (0)),                      \
			.pid = COND_CODE_1(DT_NODE_HAS_PROP(n, usb_id),                    \
				(DT_PROP_BY_IDX(n, usb_id, 1)), (0)),                      \
		},                                                                         \
	},

#define ROUTE_ELEM(node, prop, idx) ROUTE_INIT(DT_PHANDLE_BY_IDX(node, prop, idx))
#define ROUTE_CHECK_ELEM(node, prop, idx) ROUTE_CHECKS(DT_PHANDLE_BY_IDX(node, prop, idx))

/* MCUboot's own USB DFU mode (SB_CONFIG_REMAPPR_MCUBOOT_DFU_USB): sysbuild
 * enables this catalog entry in the app, which lists it after the board's. */
#define MCUBOOT_DFU_NODE DT_NODELABEL(mcuboot_usb_dfu)
#define HAS_MCUBOOT_DFU  DT_NODE_HAS_STATUS_OKAY(MCUBOOT_DFU_NODE)

#if DT_NODE_EXISTS(FWU_NODE)
DT_FOREACH_PROP_ELEM(FWU_NODE, routes, ROUTE_CHECK_ELEM)
#endif
#if DT_NODE_EXISTS(FWU_NODE) || HAS_MCUBOOT_DFU
static const struct route routes[] = {
#if DT_NODE_EXISTS(FWU_NODE)
	DT_FOREACH_PROP_ELEM(FWU_NODE, routes, ROUTE_ELEM)
#endif
#if HAS_MCUBOOT_DFU
	ROUTE_INIT(MCUBOOT_DFU_NODE)
#endif
};
static const uint8_t route_count = ARRAY_SIZE(routes);
#else
static const struct route routes[1];
static const uint8_t route_count; /* no routes declared */
#endif

static bool route_ready(const struct route *r)
{
	if ((r->info.flags & REMAPPR_FW_ROUTE_F_SOFTWARE) == 0U) {
		return false;
	}
	if (r->marker_mem != NULL && !device_is_ready(r->marker_mem)) {
		return false;
	}
	return r->reset_pin.port == NULL || gpio_is_ready_dt(&r->reset_pin);
}

uint8_t remappr_bootloader_route_count(void)
{
	return (uint8_t)route_count;
}

int remappr_bootloader_route_info(uint8_t idx, struct remappr_fw_route_info *out)
{
	if (idx >= route_count) {
		return -EINVAL;
	}
	*out = routes[idx].info;
	return 0;
}

/* ---- update settings (TBL_UPDATE) ---------------------------------------- */

/* The checks a new image confirms on, from the fw-update node's confirm-checks
 * (enum index = REMAPPR_UPDATE_CHECK_* bit); without the node, the host's
 * FW_CONFIRM. */
#define CHECK_BIT(node, prop, idx) | BIT(DT_ENUM_IDX_BY_IDX(node, prop, idx))
#if DT_NODE_EXISTS(FWU_NODE) && DT_NODE_HAS_PROP(FWU_NODE, confirm_checks)
#define DEFAULT_CHECKS (0 DT_FOREACH_PROP_ELEM(FWU_NODE, confirm_checks, CHECK_BIT))
#else
#define DEFAULT_CHECKS REMAPPR_UPDATE_CHECK_APP
#endif
/* The image has a USB HID interface a host can configure. */
#define HAS_USB_HID                                                                                	(IS_ENABLED(CONFIG_REMAPPR_HID) || IS_ENABLED(CONFIG_REMAPPR_HID_MOUSE) ||                 	 IS_ENABLED(CONFIG_REMAPPR_HID_GAMEPAD))
BUILD_ASSERT(HAS_USB_HID || !(DEFAULT_CHECKS & REMAPPR_UPDATE_CHECK_USB),
	     "remappr,fw-update confirm-checks names usb on an image without USB HID");

static struct remappr_update_settings upd; /* set == 0: every field its default */

uint16_t remappr_update_confirm_s(void)
{
	return (upd.set & REMAPPR_UPDATE_SET_CONFIRM_S) ? upd.confirm_s
							: CONFIG_REMAPPR_FW_CONFIRM_S;
}

uint8_t remappr_update_checks(void)
{
	return (upd.set & REMAPPR_UPDATE_SET_CHECKS) ? upd.checks : DEFAULT_CHECKS;
}

static uint8_t update_route(void)
{
	return (upd.set & REMAPPR_UPDATE_SET_ROUTE) ? upd.route : REMAPPR_UPDATE_ROUTE_DEFAULT;
}

/* ---- entering a route ---------------------------------------------------- */

static const struct route *pending;

static void enter_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	const struct route *r = pending;

	if (r->marker_mem != NULL) {
		int err = retained_mem_write(r->marker_mem, r->marker_offset,
					     &r->marker_value, sizeof(r->marker_value));

		if (err) {
			/* Rebooting without the marker would just restart the app. */
			LOG_ERR("Bootloader marker not written (%d)", err);
			return;
		}
	}
	LOG_INF("Rebooting into the bootloader (kind %u)", r->info.kind);
	if (r->reset_pin.port != NULL) {
		/* A pin reset, which the bootloader takes as "stay in update mode".
		 * Returns only if driving the pin failed. */
		int err = gpio_pin_configure_dt(&r->reset_pin, GPIO_OUTPUT_ACTIVE);

		LOG_ERR("Reset line not driven (%d)", err);
		return;
	}
	sys_reboot(SYS_REBOOT_WARM);
}

static K_WORK_DELAYABLE_DEFINE(enter_work, enter_work_fn);

int remappr_bootloader_enter_route(uint8_t idx, uint32_t delay_ms)
{
	if (idx >= route_count) {
		return -EINVAL;
	}
	if (!route_ready(&routes[idx])) {
		return -ENOTSUP;
	}
	pending = &routes[idx];
	(void)k_work_reschedule(&enter_work, K_MSEC(delay_ms));
	return 0;
}

static int first_software_route(void)
{
	for (uint8_t i = 0; i < route_count; i++) {
		if (route_ready(&routes[i])) {
			return i;
		}
	}
	return -ENOTSUP;
}

bool remappr_bootloader_available(void)
{
	return first_software_route() >= 0;
}

int remappr_bootloader_enter(uint32_t delay_ms)
{
	const uint8_t r = update_route();
	/* The config's route; one it names that cannot be entered (VALIDATE checked
	 * it, so a board change) falls back to the first, as no config would. */
	int idx = (r < route_count && route_ready(&routes[r])) ? r : first_software_route();

	return idx < 0 ? idx : remappr_bootloader_enter_route((uint8_t)idx, delay_ms);
}

int remappr_fw_enter_cmd(const uint8_t *arg, size_t arg_len)
{
	if (arg == NULL || arg_len != REMAPPR_FW_ENTER_ARG_LEN ||
	    memcmp(&arg[1], REMAPPR_FW_ENTER_GUARD, REMAPPR_FW_ENTER_ARG_LEN - 1U) != 0) {
		return -EINVAL;
	}
	return remappr_bootloader_enter_route(arg[0], REMAPPR_FW_ENTER_DELAY_MS);
}

#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
/* TBL_UPDATE: bounds from the decoder, then the board: a route it has and that
 * software can enter, and checks this image can tell. */
static int update_check(const uint8_t *blob, size_t len)
{
	struct remappr_update_settings u;
	int rc = remappr_config_decode_update(blob, len, &u);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	if ((u.set & REMAPPR_UPDATE_SET_ROUTE) && u.route != REMAPPR_UPDATE_ROUTE_DEFAULT &&
	    (u.route >= route_count || !route_ready(&routes[u.route]))) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if (!HAS_USB_HID && (u.set & REMAPPR_UPDATE_SET_CHECKS) &&
	    (u.checks & REMAPPR_UPDATE_CHECK_USB)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	return REMAPPR_CONFIG_OK;
}

static void update_apply(const uint8_t *blob, size_t len)
{
	if (blob == NULL || remappr_config_decode_update(blob, len, &upd) != REMAPPR_CONFIG_OK) {
		upd = (struct remappr_update_settings){0};
	}
}

REMAPPR_CONFIG_CONSUMER_DEFINE(tbl_update, update_check, update_apply);
#endif

/* ---- the ROM jump, on the next boot -------------------------------------- */

#if defined(CONFIG_REMAPPR_BOOTLOADER_ROM_JUMP)
#include <cmsis_core.h>
#include <zephyr/cache.h>

/* CMSIS: every vendor's SystemInit() puts the clocks back to their reset state
 * (on STM32: MSI on, PLLs off, no prescalers), which a ROM bootloader expects. */
extern void SystemInit(void);

BUILD_ASSERT(CONFIG_REMAPPR_BOOTLOADER_ROM_JUMP_INIT_PRIORITY >
			     CONFIG_RETAINED_MEM_INIT_PRIORITY &&
		     CONFIG_REMAPPR_BOOTLOADER_ROM_JUMP_INIT_PRIORITY <
			     CONFIG_KERNEL_INIT_PRIORITY_DEVICE,
	     "the ROM-jump check reads the marker through the retained-mem driver "
	     "(POST_KERNEL) and must run before the USB device controller");

static FUNC_NORETURN void rom_jump(uint32_t base)
{
	const uint32_t sp = ((const volatile uint32_t *)base)[0];
	const uint32_t pc = ((const volatile uint32_t *)base)[1];

	__disable_irq();
	SysTick->CTRL = 0U;
	for (size_t i = 0; i < ARRAY_SIZE(NVIC->ICER); i++) {
		NVIC->ICER[i] = 0xFFFFFFFFU;
		NVIC->ICPR[i] = 0xFFFFFFFFU;
	}
#if defined(CONFIG_CACHE_MANAGEMENT)
	/* A ROM bootloader expects the caches as reset left them (off). */
	sys_cache_instr_disable();
	sys_cache_data_disable();
#endif
	SystemInit();
#if defined(__MPU_PRESENT) && __MPU_PRESENT
	ARM_MPU_Disable(); /* the kernel's regions (stack guards) are not the ROM's */
#endif
	SCB->VTOR = base;
	__DSB();
	__ISB();
	__enable_irq(); /* every source is masked in the NVIC; the ROM expects PRIMASK clear */
	/* Back to the main stack in privileged thread mode (Zephyr boots on PSP),
	 * drop the kernel's stack limits (ARMv8-M: the ROM's stack sits below
	 * MSPLIM and would fault STKOF), load the ROM's stack pointer and branch
	 * to its reset vector. */
	__asm__ volatile("movs r2, #0\n"
			 "msr control, r2\n"
			 "isb\n"
#if defined(CONFIG_CPU_CORTEX_M_HAS_SPLIM)
			 "msr msplim, r2\n"
			 "msr psplim, r2\n"
#endif
			 "msr msp, %0\n"
			 "bx %1\n" ::"r"(sp),
			 "r"(pc)
			 : "r2", "memory");
	CODE_UNREACHABLE;
}

/* Runs right after the retained-memory drivers (POST_KERNEL) and before the
 * USB stack claims its pins: a marker left by ENTER_BOOTLOADER means "this
 * boot goes to the ROM". */
static int rom_jump_check(void)
{
	for (uint8_t i = 0; i < route_count; i++) {
		const struct route *r = &routes[i];
		uint8_t v = 0U;

		if (r->rom_jump == 0U || !device_is_ready(r->marker_mem) ||
		    retained_mem_read(r->marker_mem, r->marker_offset, &v, sizeof(v)) != 0 ||
		    v != r->marker_value) {
			continue;
		}
		v = 0U; /* one shot: the next reset runs the app again */
		(void)retained_mem_write(r->marker_mem, r->marker_offset, &v, sizeof(v));
		rom_jump(r->rom_jump);
	}
	return 0;
}

SYS_INIT(rom_jump_check, POST_KERNEL, CONFIG_REMAPPR_BOOTLOADER_ROM_JUMP_INIT_PRIORITY);
#endif /* CONFIG_REMAPPR_BOOTLOADER_ROM_JUMP */

/* ---- FW_GET_INFO --------------------------------------------------------- */

/* fw-route usb-serial, enum index + 1. */
#define SERIAL_HWINFO            1U
#define SERIAL_ST_UID96          2U
#define SERIAL_NORDIC_DEVICEADDR 3U

/* @p digits uppercase hex digits of @p v into @p out (no snprintf: it would add
 * the formatter to images that have none). @return @p digits. */
static size_t put_hex(uint32_t v, size_t digits, char *out)
{
	for (size_t i = 0; i < digits; i++) {
		out[i] = "0123456789ABCDEF"[(v >> (4U * (digits - 1U - i))) & 0xFU];
	}
	return digits;
}

/* The serial route bootloader @p fmt shows for this chip into @p out (>= 16 B,
 * not terminated). @return its length, or 0 when this chip cannot make it. */
static size_t boot_serial(uint8_t fmt, const uint8_t *uid, ssize_t uid_len, char *out)
{
	switch (fmt) {
	case SERIAL_HWINFO: {
		/* The last 8 bytes, as Zephyr's USB device stack makes its serial. */
		size_t n = 0;

		for (ssize_t i = MAX(uid_len - 8, 0); i < uid_len; i++) {
			n += put_hex(uid[i], 2, &out[n]);
		}
		return n;
	}
	case SERIAL_ST_UID96:
		/* Zephyr's STM32 hwinfo is UID words 2, 1, 0, each big-endian; the
		 * ROM shows hex8(w0 + w2) then the top 16 bits of w1 (AN2606). */
		if (uid_len != 12) {
			return 0;
		}
		return put_hex(sys_get_be32(&uid[8]) + sys_get_be32(uid), 8, out) +
		       put_hex(sys_get_be32(&uid[4]) >> 16, 4, &out[8]);
	case SERIAL_NORDIC_DEVICEADDR:
#if defined(CONFIG_SOC_SERIES_NRF52)
		return put_hex((NRF_FICR->DEVICEADDR[1] | 0xC000U) & 0xFFFFU, 4, out) +
		       put_hex(NRF_FICR->DEVICEADDR[0], 8, &out[4]);
#else
		return 0;
#endif
	default:
		return 0;
	}
}

uint8_t remappr_fw_image_class(void)
{
	if (IS_ENABLED(CONFIG_REMAPPR_IMAGE_DONGLE)) {
		return REMAPPR_FW_CLASS_DONGLE;
	}
	if (IS_ENABLED(CONFIG_REMAPPR_IMAGE_COPROC)) {
		return REMAPPR_FW_CLASS_COPROC;
	}
	if (IS_ENABLED(CONFIG_REMAPPR_NODE_KEYBOARD)) {
		return REMAPPR_FW_CLASS_KEYBOARD;
	}
	if (IS_ENABLED(CONFIG_REMAPPR_NODE_MOUSE)) {
		return REMAPPR_FW_CLASS_MOUSE;
	}
	if (IS_ENABLED(CONFIG_REMAPPR_NODE_JOYSTICK)) {
		return REMAPPR_FW_CLASS_JOYSTICK;
	}
	return REMAPPR_FW_CLASS_SIM;
}

/* Append one record; false when it does not fit. */
static bool put_rec(uint8_t *buf, size_t cap, size_t *o, uint8_t type, const void *v,
		    size_t len)
{
	if (len > UINT8_MAX || *o + 2U + len > cap) {
		return false;
	}
	buf[(*o)++] = type;
	buf[(*o)++] = (uint8_t)len;
	memcpy(&buf[*o], v, len);
	*o += len;
	return true;
}

BUILD_ASSERT(sizeof(CONFIG_REMAPPR_HW_ID) > 1U &&
		     sizeof(CONFIG_REMAPPR_HW_ID) - 1U <= REMAPPR_FW_HW_ID_MAX,
	     "CONFIG_REMAPPR_HW_ID: 1 to REMAPPR_FW_HW_ID_MAX characters");

size_t remappr_fw_info_build(uint8_t *buf, size_t cap)
{
	size_t o = 0;
	const uint8_t cls = remappr_fw_image_class();
	uint8_t uid[16];
	ssize_t uid_len = hwinfo_get_device_id(uid, sizeof(uid));
	const uint8_t main_ver[4] = {REMAPPR_FW_INFO_IMAGE_MAIN, APP_VERSION_MAJOR,
				     APP_VERSION_MINOR, APP_PATCHLEVEL};

	if (!put_rec(buf, cap, &o, REMAPPR_FW_INFO_CLASS, &cls, 1U) ||
	    (uid_len > 0 &&
	     !put_rec(buf, cap, &o, REMAPPR_FW_INFO_UNIT_ID, uid, (size_t)uid_len)) ||
	    !put_rec(buf, cap, &o, REMAPPR_FW_INFO_BOARD, CONFIG_BOARD_TARGET,
		     sizeof(CONFIG_BOARD_TARGET) - 1U) ||
	    !put_rec(buf, cap, &o, REMAPPR_FW_INFO_HW_ID, CONFIG_REMAPPR_HW_ID,
		     sizeof(CONFIG_REMAPPR_HW_ID) - 1U) ||
	    !put_rec(buf, cap, &o, REMAPPR_FW_INFO_VERSION, main_ver, sizeof(main_ver))) {
		return 0;
	}
#if defined(CONFIG_REMAPPR_RADIO_SPI)
	uint8_t cv[4] = {REMAPPR_FW_INFO_IMAGE_COPROC};

	if (remappr_radio_coproc_version(&cv[1]) &&
	    !put_rec(buf, cap, &o, REMAPPR_FW_INFO_VERSION, cv, sizeof(cv))) {
		return 0;
	}
#endif
#if DT_HAS_COMPAT_STATUS_OKAY(remappr_build_identity)
#define BUILD_ID DT_INST(0, remappr_build_identity)
	BUILD_ASSERT(DT_PROP_LEN(BUILD_ID, hw_hash) == 32, "hw-hash is a SHA-256");
	static const uint8_t hw_hash[] = DT_PROP(BUILD_ID, hw_hash);

	if (!put_rec(buf, cap, &o, REMAPPR_FW_INFO_HW_HASH, hw_hash, sizeof(hw_hash)) ||
	    !put_rec(buf, cap, &o, REMAPPR_FW_INFO_SOURCE, DT_PROP(BUILD_ID, source),
		     sizeof(DT_PROP(BUILD_ID, source)) - 1U)) {
		return 0;
	}
#endif
	for (uint8_t i = 0; i < route_count; i++) {
		const struct remappr_fw_route_info *ri = &routes[i].info;
		const uint8_t rec[8] = {i,
					ri->kind,
					ri->flags,
					ri->manual,
					(uint8_t)ri->vid,
					(uint8_t)(ri->vid >> 8),
					(uint8_t)ri->pid,
					(uint8_t)(ri->pid >> 8)};

		if (!put_rec(buf, cap, &o, REMAPPR_FW_INFO_ROUTE, rec, sizeof(rec))) {
			return 0;
		}
	}
	for (uint8_t i = 0; i < route_count; i++) {
		uint8_t rec[1 + 16 + 1] = {i};
		const size_t n = boot_serial(routes[i].usb_serial, uid, uid_len, (char *)&rec[1]);

		if (n > 0 && !put_rec(buf, cap, &o, REMAPPR_FW_INFO_BOOT_SERIAL, rec, 1U + n)) {
			return 0;
		}
	}
#if defined(CONFIG_REMAPPR_FW_SLOT)
	/* The derived route, after the declared ones: nothing to enter, the
	 * device checks the signature, and an image not confirmed reverts. */
	const uint8_t slot_route[8] = {route_count, REMAPPR_FW_ROUTE_REMAPPR_SLOT,
				       REMAPPR_FW_ROUTE_F_CHECKED | REMAPPR_FW_ROUTE_F_REVERTS};
	uint8_t slot[REMAPPR_FW_SLOT_REC_LEN];

	remappr_fw_slot_rec(slot);
	if (!put_rec(buf, cap, &o, REMAPPR_FW_INFO_ROUTE, slot_route, sizeof(slot_route)) ||
	    !put_rec(buf, cap, &o, REMAPPR_FW_INFO_SLOT, slot, sizeof(slot))) {
		return 0;
	}
#endif
	const uint16_t cs = remappr_update_confirm_s();
	const uint8_t u[5] = {(uint8_t)cs, (uint8_t)(cs >> 8), remappr_update_checks(),
			      update_route(),
			      (uint8_t)(~upd.set & (REMAPPR_UPDATE_SET_CONFIRM_S |
						    REMAPPR_UPDATE_SET_CHECKS |
						    REMAPPR_UPDATE_SET_ROUTE))};

	if (!put_rec(buf, cap, &o, REMAPPR_FW_INFO_UPDATE, u, sizeof(u))) {
		return 0;
	}
	return o;
}

int remappr_fw_info_page(const uint8_t *arg, size_t arg_len, uint8_t *out, size_t cap)
{
	uint8_t all[REMAPPR_FW_INFO_MAX];
	const size_t total = remappr_fw_info_build(all, sizeof(all));
	const size_t off = (arg_len >= 2U) ? (size_t)(arg[0] | (arg[1] << 8)) : 0U;

	if ((arg_len != 0U && arg_len != 2U) || cap < 2U || total == 0U || off > total) {
		return -EINVAL;
	}
	const size_t n = MIN(total - off, cap - 2U);

	out[0] = (uint8_t)total;
	out[1] = (uint8_t)(total >> 8);
	memcpy(&out[2], &all[off], n);
	return (int)(2U + n);
}
