/*
 * Remappr OTA device-side model (architecture plan §22, M11). The firmware
 * update SYSTEM (MCUboot + mcumgr SMP) exists since M0; M11 is hardening + UX.
 * This pure-C module is the device-side substrate for that UX:
 *
 *   1. BOOTLOADER_COMMAND codec — the body of the node-bus CONTROL packet
 *      (REMAPPR_PKT_BOOTLOADER_COMMAND = 0x0C, §12) the main floods downstream
 *      to coordinate a cluster-wide update: enter MCUboot recovery, abort a
 *      pending entry, or confirm the running image. Same flood/apply shape as
 *      the §7 downstream verbs (RGB/haptic/OLED). The handler that emits
 *      all-keys-released (rule #7) and writes the retention register lives in
 *      the subsys glue (M11b); this layer only frames the command.
 *
 *   2. OTA status state machine — the device-side progress model an LED/feedback
 *      layer renders while an SMP transfer runs (idle/downloading/verifying/
 *      applying/rebooting/confirming/error). Display-agnostic: it emits an
 *      abstract UX hint, not colors.
 *
 * Pure C, no Zephyr dependency, no allocation, no floating point — native_sim
 * testable and shared by the control/node_bus glue and the LED UX layer.
 *
 * Serialization rule (§12 applies bus-wide): little-endian, field-by-field;
 * structs are never cast to the wire.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_OTA_H_
#define REMAPPR_OTA_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==========================================================================
 * BOOTLOADER_COMMAND codec (§12/§22) — node-bus pkt 0x0C body
 * ========================================================================== */

/**
 * Bootloader command verb. IDs are frozen wire values (body byte 0) — append
 * only, never renumber.
 */
enum remappr_bl_command {
	REMAPPR_BL_NONE      = 0x00, /* no-op */
	REMAPPR_BL_ENTER_DFU = 0x01, /* coordinated reboot into MCUboot recovery */
	REMAPPR_BL_ABORT     = 0x02, /* cancel a scheduled/pending DFU entry */
	REMAPPR_BL_CONFIRM   = 0x03, /* MCUboot test-confirm the running image */
	REMAPPR_BL_COMMAND_COUNT,
};

/** Also update the radio MCU + main MCU as an atomic pair (§36). */
#define REMAPPR_BL_FLAG_ATOMIC_PAIR (1U << 0)
/** Enter even while input is active — skip the idle-wait (recovery path). */
#define REMAPPR_BL_FLAG_FORCE       (1U << 1)

/** Decoded BOOTLOADER_COMMAND (§22 body). Host representation — not the wire. */
struct remappr_bootloader_command {
	uint8_t  command;  /* enum remappr_bl_command */
	uint8_t  flags;    /* REMAPPR_BL_FLAG_* */
	uint8_t  image;    /* MCUboot image index: 0 = main app, 1 = radio MCU */
	uint16_t delay_ms; /* coordinated reboot delay (cluster enters DFU in one window) */
};

/** BOOTLOADER_COMMAND wire body length: command + flags + image + delay u16. */
#define REMAPPR_BOOTLOADER_COMMAND_LEN 5U

/**
 * Encode @p c into the 5-byte body @p out (little-endian delay). @return
 * REMAPPR_BOOTLOADER_COMMAND_LEN, or a negative errno on a NULL argument.
 */
int remappr_bootloader_command_encode(const struct remappr_bootloader_command *c,
				      uint8_t out[REMAPPR_BOOTLOADER_COMMAND_LEN]);

/**
 * Decode a 5-byte body @p in into @p c. Rejects a command at or past
 * REMAPPR_BL_COMMAND_COUNT (§36 no silent misbehavior). @return 0, negative
 * errno on a NULL arg or unknown command.
 */
int remappr_bootloader_command_decode(const uint8_t in[REMAPPR_BOOTLOADER_COMMAND_LEN],
				      struct remappr_bootloader_command *c);

/* ==========================================================================
 * OTA status state machine (§22) — device-side update-progress UX model
 * ========================================================================== */

/** Update lifecycle state. */
enum remappr_ota_state {
	REMAPPR_OTA_IDLE = 0,    /* normal operation, no update in flight */
	REMAPPR_OTA_DOWNLOADING, /* receiving image bytes over an SMP transport */
	REMAPPR_OTA_VERIFYING,   /* checking image hash/signature */
	REMAPPR_OTA_APPLYING,    /* marking the staged image for test */
	REMAPPR_OTA_REBOOTING,   /* about to reboot into the staged image */
	REMAPPR_OTA_CONFIRMING,  /* booted the test image, awaiting self-confirm */
	REMAPPR_OTA_ERROR,       /* update failed — see error */
};

/** Why an update failed (valid only in REMAPPR_OTA_ERROR). */
enum remappr_ota_error {
	REMAPPR_OTA_ERR_NONE = 0,
	REMAPPR_OTA_ERR_VERIFY,       /* signature/hash mismatch */
	REMAPPR_OTA_ERR_FLASH,        /* write/erase failure */
	REMAPPR_OTA_ERR_INCOMPATIBLE, /* image not for this target (§36) */
	REMAPPR_OTA_ERR_TIMEOUT,      /* transfer stalled */
	REMAPPR_OTA_ERR_PROTOCOL,     /* malformed/illegal transition */
	REMAPPR_OTA_ERR_ABORTED,      /* host/user aborted */
};

/**
 * Abstract UX hint — the LED/feedback layer maps these to colors/patterns, so
 * the FSM stays display-agnostic.
 */
enum remappr_ota_ux {
	REMAPPR_OTA_UX_NONE = 0, /* idle — normal operation */
	REMAPPR_OTA_UX_PROGRESS, /* downloading — render percent */
	REMAPPR_OTA_UX_BUSY,     /* verifying/applying/rebooting — indeterminate */
	REMAPPR_OTA_UX_CONFIRM,  /* awaiting confirm of the freshly booted image */
	REMAPPR_OTA_UX_ERROR,    /* failed — solid error indication */
};

/** OTA status. Treat as private — drive it through the functions below. */
struct remappr_ota_status {
	uint8_t  state;       /* enum remappr_ota_state */
	uint8_t  error;       /* enum remappr_ota_error */
	uint32_t total_bytes; /* image size from begin (0 = unknown) */
	uint32_t recv_bytes;  /* bytes received so far */
};

/** Reset @p s to IDLE with no error and no progress. */
void remappr_ota_init(struct remappr_ota_status *s);

/**
 * Begin a transfer of @p total_bytes (0 = size unknown). IDLE -> DOWNLOADING.
 * @return 0, or -EINVAL on a NULL arg or an illegal transition (state kept).
 */
int remappr_ota_begin(struct remappr_ota_status *s, uint32_t total_bytes);

/**
 * Record cumulative bytes received. Valid in DOWNLOADING; clamps to
 * total_bytes when known. @return 0, or -EINVAL on a NULL arg or wrong state.
 */
int remappr_ota_progress(struct remappr_ota_status *s, uint32_t recv_bytes);

/** DOWNLOADING -> VERIFYING. @return 0 or -EINVAL (NULL/illegal). */
int remappr_ota_download_done(struct remappr_ota_status *s);

/** VERIFYING -> APPLYING. @return 0 or -EINVAL (NULL/illegal). */
int remappr_ota_verify_ok(struct remappr_ota_status *s);

/** APPLYING -> REBOOTING. @return 0 or -EINVAL (NULL/illegal). */
int remappr_ota_apply_done(struct remappr_ota_status *s);

/**
 * The staged image has booted in test mode (post-reboot, or REBOOTING in a
 * single-process sim). IDLE/REBOOTING -> CONFIRMING.
 * @return 0 or -EINVAL (NULL/illegal).
 */
int remappr_ota_booted_test(struct remappr_ota_status *s);

/** CONFIRMING -> IDLE (image self-confirmed). @return 0 or -EINVAL. */
int remappr_ota_confirmed(struct remappr_ota_status *s);

/**
 * Abort an in-flight update from any state -> IDLE (progress cleared). A no-op
 * (returns 0) when already IDLE. @return 0, or -EINVAL on a NULL arg.
 */
int remappr_ota_abort(struct remappr_ota_status *s);

/** Move to ERROR with @p err from any state. NULL arg is a no-op. */
void remappr_ota_fail(struct remappr_ota_status *s, enum remappr_ota_error err);

/** @return download progress 0..100 (0 when total is unknown or not downloading). */
uint8_t remappr_ota_percent(const struct remappr_ota_status *s);

/** @return the abstract UX hint for the current state. */
enum remappr_ota_ux remappr_ota_ux_hint(const struct remappr_ota_status *s);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_OTA_H_ */
