/*
 * Copyright (c) 2026 Lupu Marius Gabriel
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

/**
 * @file
 * @brief Per-interface queue of HID input reports the dongle has not yet put
 *        on the USB wire.
 *
 * The dongle has one zero-copy report buffer per HID interface, so a report
 * that arrives while the host has not read the previous one must wait. A
 * single "latest state" latch collapsed a press + release that landed in the
 * same host poll gap into the release alone: the tap never reached the host.
 * This queue keeps them in order instead. It only collapses once it is full,
 * and then into its newest entry, so the oldest unsent transitions still go
 * out first.
 *
 * Pure data structure: no locking, no kernel calls. The dongle touches it
 * from its receiver loop only.
 */

#ifndef REMAPPR_DONGLE_REPORT_FIFO_H_
#define REMAPPR_DONGLE_REPORT_FIFO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#include <remappr/hid_report.h>
#include <remappr/radio_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Largest report any dongle interface carries (NKRO or gamepad). */
#define REMAPPR_RFIFO_DATA_MAX MAX(REMAPPR_KBD_NKRO_LEN, REMAPPR_RADIO_GAMEPAD_PAYLOAD)

#if defined(CONFIG_REMAPPR_DONGLE_HID_REPORT_QUEUE)
#define REMAPPR_RFIFO_DEPTH CONFIG_REMAPPR_DONGLE_HID_REPORT_QUEUE
#else
#define REMAPPR_RFIFO_DEPTH 4
#endif

struct remappr_rfifo_entry {
	uint8_t len;
	uint8_t data[REMAPPR_RFIFO_DATA_MAX];
};

struct remappr_rfifo {
	struct remappr_rfifo_entry e[REMAPPR_RFIFO_DEPTH];
	uint8_t head;
	uint8_t count;
	/** Reports folded into the newest entry because the queue was full. */
	uint32_t collapsed;
};

/** Empty @p f (the collapse counter is kept). */
void remappr_rfifo_clear(struct remappr_rfifo *f);

static inline bool remappr_rfifo_empty(const struct remappr_rfifo *f)
{
	return f->count == 0U;
}

/**
 * Queue a full-state report (keyboard, consumer, system, gamepad).
 *
 * A report equal to the newest queued one is dropped (it changes nothing).
 * A full queue overwrites its newest entry and counts a collapse.
 *
 * @retval 0 queued (or merged)
 * @retval -EINVAL @p len is 0 or larger than REMAPPR_RFIFO_DATA_MAX
 */
int remappr_rfifo_push(struct remappr_rfifo *f, const uint8_t *data, size_t len);

/**
 * Queue a mouse report. Motion is relative, so a report with the same
 * buttons as the newest queued one adds its deltas to it (saturating) rather
 * than taking a slot. A button change takes a new slot, so a click survives;
 * only a full queue folds it into the newest entry.
 *
 * @retval 0 queued (or merged)
 * @retval -EINVAL the report could not be encoded
 */
int remappr_rfifo_push_mouse(struct remappr_rfifo *f, const struct remappr_radio_mouse *m);

/** The oldest unsent report, or NULL when empty. */
const struct remappr_rfifo_entry *remappr_rfifo_peek(const struct remappr_rfifo *f);

/** Drop the oldest report (after it went on the wire). No-op when empty. */
void remappr_rfifo_pop(struct remappr_rfifo *f);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DONGLE_REPORT_FIFO_H_ */
