/*
 * Remappr firmware update routes (firmware update plan, phase 1a): the
 * bootloaders this board updates through, as its remappr,fw-update devicetree
 * node lists them (dts/bindings/remappr,fw-route.yaml), how the running image
 * reboots into one, and the FW_GET_INFO record list that reports them.
 *
 * SPDX-License-Identifier: Apache-2.0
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

/* Route flags. */
#define REMAPPR_FW_ROUTE_F_SOFTWARE (1U << 0) /* ENTER_BOOTLOADER can reach it */
#define REMAPPR_FW_ROUTE_F_MANUAL   (1U << 1) /* a person can reach it by hand */
#define REMAPPR_FW_ROUTE_F_USB_ID   (1U << 2) /* vid/pid are known */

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

#define REMAPPR_FW_CLASS_SIM      0U
#define REMAPPR_FW_CLASS_KEYBOARD 1U
#define REMAPPR_FW_CLASS_MOUSE    2U
#define REMAPPR_FW_CLASS_JOYSTICK 3U
#define REMAPPR_FW_CLASS_DONGLE   4U
#define REMAPPR_FW_CLASS_COPROC   5U

#define REMAPPR_FW_INFO_IMAGE_MAIN   0U
#define REMAPPR_FW_INFO_IMAGE_COPROC 1U

/** The whole record list fits this. */
#define REMAPPR_FW_INFO_MAX 192U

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

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BOOTLOADER_H_ */
