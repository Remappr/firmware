/*
 * Remappr firmware update routes (firmware update plan, phase 1a): the
 * bootloaders this board updates through, as its remappr,fw-update devicetree
 * node lists them (dts/bindings/remappr,fw-route.yaml), how the running image
 * reboots into one, and the FW_GET_INFO record list that reports them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BOOTLOADER_H_
#define REMAPPR_BOOTLOADER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* FW_GET_INFO route kinds: the fw-route `kind` enum, index + 1. */
#define REMAPPR_FW_ROUTE_USB_DFU        1U
#define REMAPPR_FW_ROUTE_USB_DFUSE      2U
#define REMAPPR_FW_ROUTE_UF2            3U
#define REMAPPR_FW_ROUTE_NORDIC_DFU     4U
#define REMAPPR_FW_ROUTE_MCUBOOT_SERIAL 5U
#define REMAPPR_FW_ROUTE_WB32_DFU       6U
#define REMAPPR_FW_ROUTE_REMAPPR_SLOT   7U /* derived: MCUboot + slot 1, the FW verbs */

/* Route flags. */
#define REMAPPR_FW_ROUTE_F_SOFTWARE (1U << 0) /* ENTER_BOOTLOADER can reach it */
#define REMAPPR_FW_ROUTE_F_MANUAL   (1U << 1) /* a person can reach it by hand */
#define REMAPPR_FW_ROUTE_F_USB_ID   (1U << 2) /* vid/pid are known */
#define REMAPPR_FW_ROUTE_F_CHECKED  (1U << 3) /* the device checks the image's signature */
#define REMAPPR_FW_ROUTE_F_REVERTS  (1U << 4) /* an image that is not confirmed reverts */

/** One route as FW_GET_INFO reports it. */
struct remappr_fw_route_info {
	uint8_t kind;   /* REMAPPR_FW_ROUTE_* */
	uint8_t flags;  /* REMAPPR_FW_ROUTE_F_* */
	uint8_t manual; /* fw-route `manual-entry` enum index + 1; 0 = none */
	uint16_t vid;
	uint16_t pid;
};

/** Number of routes this board declares (0 without a remappr,fw-update node). */
uint8_t remappr_bootloader_route_count(void);

/** Route @p idx. @return 0, or -EINVAL for an index past the count. */
int remappr_bootloader_route_info(uint8_t idx, struct remappr_fw_route_info *out);

/**
 * Reboot into route @p idx after @p delay_ms, so a reply sent now still reaches
 * the host. @return 0 when scheduled, -EINVAL for a bad index, -ENOTSUP when
 * the route has no software entry or its device is not ready.
 */
int remappr_bootloader_enter_route(uint8_t idx, uint32_t delay_ms);

/** True when some route can be entered from software. */
bool remappr_bootloader_available(void);

/** Enter the first route that software can enter (the keymap's bootloader
 *  action, DONGLE.ENTER_BOOTLOADER). @return as remappr_bootloader_enter_route. */
int remappr_bootloader_enter(uint32_t delay_ms);

/* ---- FW_GET_INFO --------------------------------------------------------
 * A list of records { u8 type, u8 len, len bytes }. A reader skips a type it
 * does not know, so later phases add records without a new layout. */
#define REMAPPR_FW_INFO_CLASS   0x01U /* u8 image class (REMAPPR_FW_CLASS_*) */
#define REMAPPR_FW_INFO_UNIT_ID 0x02U /* hwinfo device id, raw, up to 16 B */
#define REMAPPR_FW_INFO_BOARD   0x03U /* Zephyr board target, ASCII */
#define REMAPPR_FW_INFO_VERSION 0x04U /* u8 image (0 main, 1 coproc), major, minor, patch */
#define REMAPPR_FW_INFO_ROUTE   0x05U /* u8 index, kind, flags, manual, u16 vid, u16 pid LE */
#define REMAPPR_FW_INFO_HW_HASH 0x06U /* 32 B hardware hash (remappr,build-identity) */
#define REMAPPR_FW_INFO_SOURCE  0x07U /* ASCII: official:<product> | community:<id> | local */
/* u8 image, slot 0 version {major, minor, u16 revision LE}, slot 1 version (all
 * zero without an image), u8 REMAPPR_FW_SLOT_F_*, u32 LE largest image FW_BEGIN
 * takes. Only with the remappr-slot route. */
#define REMAPPR_FW_INFO_SLOT    0x08U
/* The update settings in force (TBL_UPDATE or defaults): u16 confirm_s LE,
 * u8 checks, u8 route (0xFF: first software route), u8 mask of the fields that
 * are defaults (REMAPPR_UPDATE_SET_* bits). */
#define REMAPPR_FW_INFO_UPDATE  0x09U
/* The USB serial a route's bootloader will show, so the host can tell which
 * unit a bootloader belongs to (phase 3): u8 route index, then ASCII. Only for
 * routes whose catalog entry names its usb-serial. */
#define REMAPPR_FW_INFO_BOOT_SERIAL 0x0AU
/* The image's hardware identity, ASCII (CONFIG_REMAPPR_HW_ID: what an update's
 * TLV 0xa1 must match). Its hardware hash is HW_HASH's first 8 bytes. */
#define REMAPPR_FW_INFO_HW_ID   0x0BU

#define REMAPPR_FW_SLOT_F_CONFIRMED (1U << 0) /* the running image is confirmed */
#define REMAPPR_FW_SLOT_F_TEST      (1U << 1) /* running a test image: reverts unless confirmed */
#define REMAPPR_FW_SLOT_F_PENDING   (1U << 2) /* slot 1 swaps in on the next reset */
#define REMAPPR_FW_SLOT_F_SLOT1     (1U << 3) /* slot 1 holds an image header */

#define REMAPPR_FW_CLASS_SIM      0U
#define REMAPPR_FW_CLASS_KEYBOARD 1U
#define REMAPPR_FW_CLASS_MOUSE    2U
#define REMAPPR_FW_CLASS_JOYSTICK 3U
#define REMAPPR_FW_CLASS_DONGLE   4U
#define REMAPPR_FW_CLASS_COPROC   5U

#define REMAPPR_FW_INFO_IMAGE_MAIN   0U
#define REMAPPR_FW_INFO_IMAGE_COPROC 1U

/** The whole record list fits this. */
#define REMAPPR_FW_INFO_MAX 256U

/**
 * Build the FW_GET_INFO record list into @p buf. @return its length, or 0 when
 * @p cap is short.
 */
size_t remappr_fw_info_build(uint8_t *buf, size_t cap);

/**
 * FW_GET_INFO reply page: the 2-byte arg is the byte offset into the record
 * list; the reply is { u16 total LE, then the list from that offset, as much as
 * fits @p cap - 2 }. @return the reply length, or -EINVAL for a bad arg or an
 * offset past the end.
 */
int remappr_fw_info_page(const uint8_t *arg, size_t arg_len, uint8_t *out, size_t cap);

/** ENTER_BOOTLOADER's argument: u8 route index, then these 4 ASCII bytes, so a
 *  stray frame cannot take the device off the bus. */
#define REMAPPR_FW_ENTER_GUARD     "DFU!"
#define REMAPPR_FW_ENTER_ARG_LEN   5U
#define REMAPPR_FW_ENTER_DELAY_MS  200U

/**
 * ENTER_BOOTLOADER: check @p arg and schedule the reboot.
 * @return 0, -EINVAL for a malformed arg or bad index, -ENOTSUP when the route
 * cannot be entered from software.
 */
int remappr_fw_enter_cmd(const uint8_t *arg, size_t arg_len);

/* ---- update settings (TBL_UPDATE, phase 2) -------------------------------- */

struct remappr_update_settings;

/** The settings in force: a config's TBL_UPDATE over the build's defaults. */
uint16_t remappr_update_confirm_s(void);
uint8_t remappr_update_checks(void);

/* ---- remappr-slot: the FW verbs (phase 2) ----------------------------------
 * The image goes into MCUboot's slot 1 while the device runs; FW_APPLY marks it
 * for a test swap and reboots, and the new image confirms itself once its
 * checks pass within the confirm window, or reboots so MCUboot reverts. */

enum remappr_fw_op {
	/* sealed; arg u8 image (0), u32 size LE, 8 B id (the first bytes of the
	 * file's SHA-256). The same size and id as a transfer that was cut off
	 * resume it. Reply: u32 bytes received (the point to resume from). */
	REMAPPR_FW_OP_BEGIN,
	/* open; arg u32 offset LE, then bytes. Below the received count the bytes
	 * are taken as a resend and dropped; at it they are written; past it the
	 * frame is refused (state). Reply: u32 bytes received. */
	REMAPPR_FW_OP_WRITE,
	/* open; reply: u8 REMAPPR_FW_XFER_*, u32 received, u32 size, 8 B id. */
	REMAPPR_FW_OP_STATUS,
	/* sealed; checks the whole image, marks it for a test swap, reboots after
	 * the reply. A refusal's reply is u8 REMAPPR_FW_APPLY_*. */
	REMAPPR_FW_OP_APPLY,
	/* sealed; keeps the running image (no-op when it is confirmed already). */
	REMAPPR_FW_OP_CONFIRM,
	/* open; drops the transfer; slot 1 is left without a valid swap request. */
	REMAPPR_FW_OP_ABORT,
};

#define REMAPPR_FW_XFER_IDLE      0U
#define REMAPPR_FW_XFER_RECEIVING 1U
#define REMAPPR_FW_XFER_COMPLETE  2U /* every byte is in: FW_APPLY next */
#define REMAPPR_FW_XFER_RESUMABLE 3U /* cut off by a reset: FW_BEGIN resumes */

#define REMAPPR_FW_APPLY_INCOMPLETE 1U /* not every byte was received */
#define REMAPPR_FW_APPLY_HEADER     2U /* no MCUboot header or TLV area */
#define REMAPPR_FW_APPLY_HASH       3U /* the image's SHA-256 TLV does not match */
#define REMAPPR_FW_APPLY_CLASS      4U /* built for another image class */
#define REMAPPR_FW_APPLY_BOARD      5U /* built for another hw_id (TLV 0xa1) */
#define REMAPPR_FW_APPLY_FLASH      6U /* flash could not be read or marked */

/* The image's protected custom TLVs (sysbuild adds them through imgtool). */
#define REMAPPR_FW_TLV_CLASS 0xA0U /* u8 image class (REMAPPR_FW_CLASS_*) */
#define REMAPPR_FW_TLV_HW_ID 0xA1U /* ASCII CONFIG_REMAPPR_HW_ID, hard-checked */
/* 8 B: the hardware view's SHA-256, truncated. Advisory: only the host reads it. */
#define REMAPPR_FW_TLV_HW_HASH 0xA2U
#define REMAPPR_FW_HW_ID_MAX   63U /* sysbuild.cmake checks the same bound */

#define REMAPPR_FW_BEGIN_ARG_LEN 13U
#define REMAPPR_FW_ID_LEN        8U
#define REMAPPR_FW_STATUS_LEN    17U

/**
 * Run one FW verb. @p out gets the reply (@p cap >= REMAPPR_FW_STATUS_LEN) and
 * @p olen its length, also on a refusal that carries one.
 * @return 0, -EINVAL for a malformed arg, or -EBUSY when the state refuses it.
 */
int remappr_fw_cmd(enum remappr_fw_op op, const uint8_t *arg, size_t arg_len, uint8_t *out,
		   size_t cap, size_t *olen);

/** The image class this build reports (REMAPPR_FW_CLASS_*). */
uint8_t remappr_fw_image_class(void);

/** FW_GET_INFO's SLOT record body (14 B) for the running image. */
#define REMAPPR_FW_SLOT_REC_LEN 14U
void remappr_fw_slot_rec(uint8_t rec[REMAPPR_FW_SLOT_REC_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BOOTLOADER_H_ */
