/*
 * Remappr OTA status state machine (architecture plan §22, M11): the
 * device-side update-progress model an LED/feedback layer renders during an
 * mcumgr SMP transfer. See lib/ota/include/remappr/ota.h. Pure C, integer-only.
 *
 * Transitions are validated: an illegal event returns -EINVAL and leaves the
 * state unchanged (the caller decides whether to fail()), so a protocol slip
 * never silently corrupts the displayed progress (§36). The explicit error
 * path is remappr_ota_fail().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/ota.h>

#include <errno.h>

void remappr_ota_init(struct remappr_ota_status *s)
{
	if (s == NULL) {
		return;
	}
	s->state = REMAPPR_OTA_IDLE;
	s->error = REMAPPR_OTA_ERR_NONE;
	s->total_bytes = 0;
	s->recv_bytes = 0;
}

/* Move to @p to only when the current state is @p from; else -EINVAL. */
static int step(struct remappr_ota_status *s, enum remappr_ota_state from,
		enum remappr_ota_state to)
{
	if (s == NULL) {
		return -EINVAL;
	}
	if (s->state != from) {
		return -EINVAL;
	}
	s->state = to;
	return 0;
}

int remappr_ota_begin(struct remappr_ota_status *s, uint32_t total_bytes)
{
	int err = step(s, REMAPPR_OTA_IDLE, REMAPPR_OTA_DOWNLOADING);

	if (err == 0) {
		s->error = REMAPPR_OTA_ERR_NONE;
		s->total_bytes = total_bytes;
		s->recv_bytes = 0;
	}
	return err;
}

int remappr_ota_progress(struct remappr_ota_status *s, uint32_t recv_bytes)
{
	if (s == NULL) {
		return -EINVAL;
	}
	if (s->state != REMAPPR_OTA_DOWNLOADING) {
		return -EINVAL;
	}
	if (s->total_bytes != 0 && recv_bytes > s->total_bytes) {
		recv_bytes = s->total_bytes;
	}
	s->recv_bytes = recv_bytes;
	return 0;
}

int remappr_ota_download_done(struct remappr_ota_status *s)
{
	return step(s, REMAPPR_OTA_DOWNLOADING, REMAPPR_OTA_VERIFYING);
}

int remappr_ota_verify_ok(struct remappr_ota_status *s)
{
	return step(s, REMAPPR_OTA_VERIFYING, REMAPPR_OTA_APPLYING);
}

int remappr_ota_apply_done(struct remappr_ota_status *s)
{
	return step(s, REMAPPR_OTA_APPLYING, REMAPPR_OTA_REBOOTING);
}

int remappr_ota_booted_test(struct remappr_ota_status *s)
{
	if (s == NULL) {
		return -EINVAL;
	}
	/* Reachable from a fresh boot (FSM re-init'd to IDLE) when MCUboot
	 * reports a test image, or directly from REBOOTING in a single-process
	 * simulation. */
	if (s->state != REMAPPR_OTA_IDLE && s->state != REMAPPR_OTA_REBOOTING) {
		return -EINVAL;
	}
	s->state = REMAPPR_OTA_CONFIRMING;
	return 0;
}

int remappr_ota_confirmed(struct remappr_ota_status *s)
{
	int err = step(s, REMAPPR_OTA_CONFIRMING, REMAPPR_OTA_IDLE);

	if (err == 0) {
		s->total_bytes = 0;
		s->recv_bytes = 0;
	}
	return err;
}

int remappr_ota_abort(struct remappr_ota_status *s)
{
	if (s == NULL) {
		return -EINVAL;
	}
	s->state = REMAPPR_OTA_IDLE;
	s->error = REMAPPR_OTA_ERR_NONE;
	s->total_bytes = 0;
	s->recv_bytes = 0;
	return 0;
}

void remappr_ota_fail(struct remappr_ota_status *s, enum remappr_ota_error err)
{
	if (s == NULL) {
		return;
	}
	s->state = REMAPPR_OTA_ERROR;
	s->error = err;
}

uint8_t remappr_ota_percent(const struct remappr_ota_status *s)
{
	uint32_t pct;

	if (s == NULL || s->state != REMAPPR_OTA_DOWNLOADING ||
	    s->total_bytes == 0) {
		return 0;
	}
	pct = (uint32_t)(((uint64_t)s->recv_bytes * 100U) / s->total_bytes);
	return (uint8_t)(pct > 100U ? 100U : pct);
}

enum remappr_ota_ux remappr_ota_ux_hint(const struct remappr_ota_status *s)
{
	if (s == NULL) {
		return REMAPPR_OTA_UX_NONE;
	}
	switch (s->state) {
	case REMAPPR_OTA_DOWNLOADING:
		return REMAPPR_OTA_UX_PROGRESS;
	case REMAPPR_OTA_VERIFYING:
	case REMAPPR_OTA_APPLYING:
	case REMAPPR_OTA_REBOOTING:
		return REMAPPR_OTA_UX_BUSY;
	case REMAPPR_OTA_CONFIRMING:
		return REMAPPR_OTA_UX_CONFIRM;
	case REMAPPR_OTA_ERROR:
		return REMAPPR_OTA_UX_ERROR;
	case REMAPPR_OTA_IDLE:
	default:
		return REMAPPR_OTA_UX_NONE;
	}
}
