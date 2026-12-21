// Pattern check: no GoF pattern (-) — rejected — a small fixed array queue with per pipe flags and one arming rule
/*
 * lib/peer_link hub ACK queue (docs/plans/universal-device-model.md §8.4): what the
 * hub owes each pipe (frames, the POLL echo, the resume flag), built into one
 * container at a time for the PHY's ack_put(). ESB keeps a pipe's ACK payload
 * until that pipe's next new frame, which proves it arrived; the PHY can hold
 * one payload, so an armed pipe that went silent yields to a pipe with work.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/peer_link.h>
#include <remappr/dongle_hub.h>

#include <string.h>

#define BIT16(n) ((uint16_t)(1U << (n)))

void remappr_plink_hub_init(struct remappr_plink_hub *h)
{
	if (h != NULL) {
		memset(h, 0, sizeof(*h));
	}
}

static int q_first(const struct remappr_plink_hub *h, uint8_t pipe)
{
	for (uint8_t i = 0; i < h->count; i++) {
		if (h->q[i].pipe == pipe) {
			return i;
		}
	}
	return -1;
}

static uint8_t q_count(const struct remappr_plink_hub *h, uint8_t pipe)
{
	uint8_t n = 0U;

	for (uint8_t i = 0; i < h->count; i++) {
		n += (h->q[i].pipe == pipe) ? 1U : 0U;
	}
	return n;
}

static void q_remove(struct remappr_plink_hub *h, uint8_t idx)
{
	memmove(&h->q[idx], &h->q[idx + 1U], (size_t)(h->count - idx - 1U) * sizeof(h->q[0]));
	h->count--;
}

static void flush_pipe(struct remappr_plink_hub *h, uint8_t pipe)
{
	for (int i = q_first(h, pipe); i >= 0; i = q_first(h, pipe)) {
		q_remove(h, (uint8_t)i);
	}
	h->echo_mask &= (uint16_t)~BIT16(pipe);
	h->resume_mask &= (uint16_t)~BIT16(pipe);
}

int remappr_plink_hub_push(struct remappr_plink_hub *h, uint8_t pipe, const uint8_t *frame,
			   size_t len)
{
	if (h == NULL || frame == NULL || len == 0U || pipe >= REMAPPR_PLINK_HUB_PIPES) {
		return REMAPPR_RP_EINVAL;
	}
	if (len > REMAPPR_PLINK_FRAME_MAX) {
		return REMAPPR_RP_ETOOLONG;
	}
	/* A session reply starts a new session: what the old one left is junk. */
	if (pipe != REMAPPR_RADIO_PIPE_PAIRING && frame[0] == REMAPPR_RADIO_REPORT_PAIR) {
		flush_pipe(h, pipe);
	}
	if (h->count == CONFIG_REMAPPR_PEER_LINK_HUB_DEPTH) {
		if (pipe != REMAPPR_RADIO_PIPE_PAIRING) {
			return REMAPPR_RP_ENOSPC;
		}
		/* A lost member's frames wait for good; its replacement must still
		 * hear the pairing reply. The node bus repeats what matters. */
		q_remove(h, 0U);
	}
	h->q[h->count].pipe = pipe;
	h->q[h->count].len = (uint8_t)len;
	h->q[h->count].seq = h->next_seq++;
	memcpy(h->q[h->count].data, frame, len);
	h->count++;
	return REMAPPR_RP_OK;
}

void remappr_plink_hub_echo(struct remappr_plink_hub *h, uint8_t pipe, uint32_t t1, uint32_t t2)
{
	if (h == NULL || pipe >= REMAPPR_PLINK_HUB_PIPES) {
		return;
	}
	h->echo_t1[pipe] = t1;
	h->echo_t2[pipe] = t2;
	h->echo_mask |= BIT16(pipe);
}

void remappr_plink_hub_heard(struct remappr_plink_hub *h, const struct remappr_hub *hub,
			     uint8_t pipe, uint32_t now_us)
{
	if (h == NULL || hub == NULL || pipe >= REMAPPR_PLINK_HUB_PIPES) {
		return;
	}
	h->heard_us[pipe] = now_us;
	h->blocked_mask &= (uint16_t)~BIT16(pipe); /* a new frame clears the PHY's drop mark */
	if (pipe == REMAPPR_RADIO_PIPE_PAIRING) {
		return;
	}
	const struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	if (pp->bonded && !pp->session_up) {
		h->resume_mask |= BIT16(pipe);
	} else {
		h->resume_mask &= (uint16_t)~BIT16(pipe);
	}
}

void remappr_plink_hub_delivered(struct remappr_plink_hub *h, uint8_t pipe)
{
	if (h == NULL || !h->armed || h->armed_out.pipe != pipe) {
		return;
	}
	const struct remappr_plink_hub_out *a = &h->armed_out;

	h->armed = false;
	if ((a->buf[0] & REMAPPR_PLINK_F_RESUME) != 0U) {
		h->resume_mask &= (uint16_t)~BIT16(pipe);
	}
	if (a->item == REMAPPR_PLINK_HUB_I_ECHO && h->echo_t1[pipe] == a->echo_t1) {
		h->echo_mask &= (uint16_t)~BIT16(pipe); /* not a newer echo */
	}
	if (a->item != REMAPPR_PLINK_HUB_I_FRAME) {
		return;
	}
	for (uint8_t i = 0; i < h->count; i++) {
		if (h->q[i].pipe == pipe && h->q[i].seq == a->seq) {
			q_remove(h, i);
			return;
		}
	}
}

static bool has_work(const struct remappr_plink_hub *h, uint8_t pipe)
{
	return q_first(h, pipe) >= 0 || ((h->echo_mask | h->resume_mask) & BIT16(pipe)) != 0U;
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* The next container for @p pipe: its frames first, then the echo. Every POLL
 * renews the echo, so an echo first would hold the frames back for good. */
static bool build(const struct remappr_plink_hub *h, uint8_t pipe,
		  struct remappr_plink_hub_out *out)
{
	uint8_t frames = q_count(h, pipe);
	bool echo = (h->echo_mask & BIT16(pipe)) != 0U;
	uint8_t flags = ((h->resume_mask & BIT16(pipe)) != 0U) ? REMAPPR_PLINK_F_RESUME : 0U;
	int idx = q_first(h, pipe);

	out->pipe = pipe;
	if (idx >= 0) {
		out->item = REMAPPR_PLINK_HUB_I_FRAME;
		out->buf[0] = flags | ((frames > 1U || echo) ? REMAPPR_PLINK_F_MORE : 0U);
		memcpy(&out->buf[1], h->q[idx].data, h->q[idx].len);
		out->len = (uint8_t)(1U + h->q[idx].len);
		out->seq = h->q[idx].seq;
		return true;
	}
	if (echo) {
		out->item = REMAPPR_PLINK_HUB_I_ECHO;
		out->buf[0] = flags | REMAPPR_PLINK_F_ECHO;
		put_le32(&out->buf[1], h->echo_t1[pipe]);
		put_le32(&out->buf[5], h->echo_t2[pipe]);
		out->len = 1U + REMAPPR_PLINK_ECHO_LEN;
		out->echo_t1 = h->echo_t1[pipe];
		return true;
	}
	if (flags != 0U) {
		out->item = REMAPPR_PLINK_HUB_I_FLAGS;
		out->buf[0] = flags;
		out->len = 1U;
		return true;
	}
	return false;
}

enum remappr_plink_hub_verdict remappr_plink_hub_next(struct remappr_plink_hub *h,
						      uint32_t now_us,
						      struct remappr_plink_hub_out *out)
{
	if (h == NULL || out == NULL) {
		return REMAPPR_PLINK_HUB_IDLE;
	}
	if (h->armed) {
		uint8_t ap = h->armed_out.pipe;
		uint32_t last = ((int32_t)(h->heard_us[ap] - h->armed_us) > 0) ? h->heard_us[ap]
										: h->armed_us;

		uint32_t stale = (ap == REMAPPR_RADIO_PIPE_PAIRING) ? REMAPPR_PLINK_HUB_STALE_PAIR_US
								 : REMAPPR_PLINK_HUB_STALE_US;

		if ((int32_t)(now_us - (last + stale)) < 0) {
			return REMAPPR_PLINK_HUB_IDLE;
		}
		for (uint8_t p = 0; p < REMAPPR_PLINK_HUB_PIPES; p++) {
			if (p != ap && (h->blocked_mask & BIT16(p)) == 0U && has_work(h, p)) {
				return REMAPPR_PLINK_HUB_DROP;
			}
		}
		return REMAPPR_PLINK_HUB_IDLE;
	}
	for (uint8_t i = 0; i < REMAPPR_PLINK_HUB_PIPES; i++) {
		uint8_t p = (uint8_t)((h->rr + i) % REMAPPR_PLINK_HUB_PIPES);

		if ((h->blocked_mask & BIT16(p)) == 0U && build(h, p, out)) {
			return REMAPPR_PLINK_HUB_ARM;
		}
	}
	return REMAPPR_PLINK_HUB_IDLE;
}

void remappr_plink_hub_armed(struct remappr_plink_hub *h, const struct remappr_plink_hub_out *out,
			     uint32_t now_us)
{
	if (h == NULL || out == NULL) {
		return;
	}
	h->armed = true;
	h->armed_out = *out;
	h->armed_us = now_us;
	h->rr = (uint8_t)((out->pipe + 1U) % REMAPPR_PLINK_HUB_PIPES);
}

void remappr_plink_hub_dropped(struct remappr_plink_hub *h)
{
	if (h == NULL || !h->armed) {
		return;
	}
	h->blocked_mask |= BIT16(h->armed_out.pipe);
	h->armed = false;
}
