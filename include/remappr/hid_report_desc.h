/*
 * Shared USB HID report descriptors.
 *
 * The dongle's composite device (app/dongle/src/usb.c) and the keyboard/mouse
 * node interfaces (subsys/remappr/hid) MUST describe byte-for-byte identical
 * reports: a radio-relayed KBD/mouse/consumer/system payload is submitted by the
 * dongle verbatim, so any divergence would corrupt the relayed report. These
 * macros are the single source of that contract.
 *
 * Each macro is the initializer-list *body* of a
 *   static const uint8_t name[] = { REMAPPR_HID_*_REPORT_DESC };
 * kept as a macro rather than a shared array object so every translation unit
 * instantiates only the descriptors it references (no unused-const-variable
 * under -Werror, no cross-image bloat).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_HID_REPORT_DESC_H_
#define REMAPPR_HID_REPORT_DESC_H_

#include <zephyr/usb/class/hid.h> /* HID_* report-item macros */

#include <remappr/hid_report.h> /* REMAPPR_KBD_USAGE_MAX */

/* NKRO keyboard: modifier byte (usages 0xE0..0xE7) + a usage bitmap
 * 0x00..REMAPPR_KBD_USAGE_MAX. No report ID (single report). Report protocol
 * only; boot (6KRO) is negotiated by the boot subclass on the interface. */
#define REMAPPR_HID_KBD_REPORT_DESC                                            \
	HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),                                 \
	HID_USAGE(HID_USAGE_GEN_DESKTOP_KEYBOARD),                             \
	HID_COLLECTION(HID_COLLECTION_APPLICATION),                            \
		HID_USAGE_PAGE(HID_USAGE_GEN_KEYBOARD),                        \
		HID_USAGE_MIN8(0xE0),                                          \
		HID_USAGE_MAX8(0xE7),                                         \
		HID_LOGICAL_MIN8(0),                                          \
		HID_LOGICAL_MAX8(1),                                          \
		HID_REPORT_SIZE(1),                                          \
		HID_REPORT_COUNT(8),                                         \
		HID_INPUT(0x02), /* Data,Var,Abs */                          \
		HID_USAGE_PAGE(HID_USAGE_GEN_KEYBOARD),                       \
		HID_USAGE_MIN8(0x00),                                        \
		HID_USAGE_MAX8(REMAPPR_KBD_USAGE_MAX),                       \
		HID_LOGICAL_MIN8(0),                                          \
		HID_LOGICAL_MAX8(1),                                          \
		HID_REPORT_SIZE(1),                                          \
		HID_REPORT_COUNT(REMAPPR_KBD_USAGE_MAX + 1),                 \
		HID_INPUT(0x02), /* Data,Var,Abs */                          \
	HID_END_COLLECTION

/* Mouse: [buttons u8 | dx i16 | dy i16 | wheel i8 | AC-pan i8] = 7 bytes,
 * matching the radio mouse payload field-for-field. */
#define REMAPPR_HID_MOUSE_REPORT_DESC                                          \
	HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),                                 \
	HID_USAGE(HID_USAGE_GEN_DESKTOP_MOUSE),                                \
	HID_COLLECTION(HID_COLLECTION_APPLICATION),                            \
		HID_USAGE(HID_USAGE_GEN_DESKTOP_POINTER),                      \
		HID_COLLECTION(HID_COLLECTION_PHYSICAL),                       \
			HID_USAGE_PAGE(HID_USAGE_GEN_BUTTON),                  \
			HID_USAGE_MIN8(0x01),                                 \
			HID_USAGE_MAX8(0x08),                                 \
			HID_LOGICAL_MIN8(0),                                  \
			HID_LOGICAL_MAX8(1),                                  \
			HID_REPORT_SIZE(1),                                  \
			HID_REPORT_COUNT(8),                                 \
			HID_INPUT(0x02), /* Data,Var,Abs */                  \
			HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),                \
			HID_USAGE(HID_USAGE_GEN_DESKTOP_X),                   \
			HID_USAGE(HID_USAGE_GEN_DESKTOP_Y),                   \
			HID_LOGICAL_MIN16(0x01, 0x80), /* -32767 */           \
			HID_LOGICAL_MAX16(0xFF, 0x7F), /*  32767 */           \
			HID_REPORT_SIZE(16),                                 \
			HID_REPORT_COUNT(2),                                 \
			HID_INPUT(0x06), /* Data,Var,Rel */                  \
			HID_USAGE(HID_USAGE_GEN_DESKTOP_WHEEL),               \
			HID_LOGICAL_MIN8(-127),                              \
			HID_LOGICAL_MAX8(127),                               \
			HID_REPORT_SIZE(8),                                  \
			HID_REPORT_COUNT(1),                                 \
			HID_INPUT(0x06), /* Data,Var,Rel */                  \
			HID_USAGE_PAGE(0x0C), /* Consumer */                  \
			HID_USAGE16(0x0238), /* AC Pan */                     \
			HID_REPORT_SIZE(8),                                  \
			HID_REPORT_COUNT(1),                                 \
			HID_INPUT(0x06), /* Data,Var,Rel */                  \
		HID_END_COLLECTION,                                           \
	HID_END_COLLECTION

/* Consumer control (media keys): one 16-bit array slot carrying the active
 * Consumer-page usage (0 = released). Input-only; no boot protocol. */
#define REMAPPR_HID_CONSUMER_REPORT_DESC                                       \
	HID_USAGE_PAGE(0x0C), /* Consumer */                                   \
	HID_USAGE(0x01),      /* Consumer Control */                           \
	HID_COLLECTION(HID_COLLECTION_APPLICATION),                            \
		HID_LOGICAL_MIN8(0),                                          \
		HID_LOGICAL_MAX16(0xFF, 0x0F), /* 0x0FFF */                   \
		HID_USAGE_MIN8(0),                                           \
		HID_USAGE_MAX16(0xFF, 0x0F),                                 \
		HID_REPORT_SIZE(16),                                         \
		HID_REPORT_COUNT(1),                                         \
		HID_INPUT(0x00), /* Data,Array,Abs */                        \
	HID_END_COLLECTION

/* System control (power/sleep/wake): one 16-bit array slot carrying the active
 * Generic-Desktop System Control usage (0 = released). Input-only. */
#define REMAPPR_HID_SYSTEM_REPORT_DESC                                         \
	HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),                                 \
	HID_USAGE(0x80), /* System Control */                                  \
	HID_COLLECTION(HID_COLLECTION_APPLICATION),                            \
		HID_LOGICAL_MIN8(0),                                          \
		HID_LOGICAL_MAX16(0xB7, 0x00),                               \
		HID_USAGE_MIN8(0),                                           \
		HID_USAGE_MAX16(0xB7, 0x00),                                 \
		HID_REPORT_SIZE(16),                                         \
		HID_REPORT_COUNT(1),                                         \
		HID_INPUT(0x00), /* Data,Array,Abs */                        \
	HID_END_COLLECTION

#endif /* REMAPPR_HID_REPORT_DESC_H_ */
