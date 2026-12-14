/*
 * RUCP §9.2 universal-response fragmentation — emit side.
 * See lib/control_frag/include/remappr/control_frag.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_frag.h>
#include <remappr/control.h> /* UCH layout, 0xE2 tag, FRAG/RESP flag bits */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

/* Frame layout: [transport tag:1][UCH:8][inner...]; UCH.flags is the 3rd UCH
 * byte, i.e. byte index 1 (tag) + 2 (UCH offset) = 3 in the framed buffer. */
#define FRAG_HDR_LEN  (1U + REMAPPR_UCH_LEN)
#define FRAG_FLAGS_IX (1U + 2U)

/* The reserved u16 at UCH off 6 (§4.2) carries the per-fragment sequence:
 * off 6 = frag_index (0-based), off 7 = frag_count (total fragments in the
 * chain). Framed offsets = 1 (tag) + the UCH offset. A receiver checks the
 * indices are contiguous to detect a fragment lost in transit (e.g. a host
 * hidraw drop) instead of silently returning a truncated response. Both stay 0
 * on a single-frame reply, so the field reads as before to a legacy receiver. */
#define FRAG_SEQ_IX   (1U + 6U)
#define FRAG_CNT_IX   (1U + 7U)

int remappr_control_frag_send(const uint8_t *full, size_t full_len,
			      size_t frame_cap,
			      int (*send)(const uint8_t *frame, size_t len))
{
	if (full == NULL || send == NULL || frame_cap == 0U || full_len == 0U) {
		return -EINVAL;
	}

	/* Fits one frame: emit verbatim. This is the path for legacy and sealed
	 * replies (always single-frame) AND for short plaintext status frames that
	 * are below FRAG_HDR_LEN — e.g. the §19 FINISH ack is a 6-byte RESP_HDR with
	 * no data. Only the fragmenting path below needs a UCH header, so a sub-header
	 * reply that fits must not be rejected here. No FRAG flags touched. */
	if (full_len <= frame_cap) {
		return send(full, full_len);
	}

	/* Fragmenting path: only a universal (0xE2) response carries a UCH to
	 * re-stamp per fragment; an oversized non-universal buffer would have to be
	 * mis-split. Every emitted frame needs room for the header, so both the
	 * buffer and the frame cap must clear FRAG_HDR_LEN (the latter keeps the
	 * chunk size below positive). */
	if (full[0] != REMAPPR_CONTROL_UNIVERSAL_TAG ||
	    full_len < FRAG_HDR_LEN || frame_cap <= FRAG_HDR_LEN) {
		return -EMSGSIZE;
	}

	uint8_t frame[REMAPPR_CONTROL_FRAME_CAP];

	if (frame_cap > sizeof(frame)) {
		return -EMSGSIZE;
	}

	const uint8_t *inner = &full[FRAG_HDR_LEN];
	const size_t inner_len = full_len - FRAG_HDR_LEN;
	const size_t chunk = frame_cap - FRAG_HDR_LEN;
	const size_t nfrags = (inner_len + chunk - 1U) / chunk;
	/* The seq rides one byte each, so it can index at most 255 fragments — far
	 * beyond any real response (the receiver's reassembly cap is a few KiB). A
	 * larger chain falls back to count 0 (no seq); the receiver then reassembles
	 * on the FRAG_MORE boundary as before, without gap detection. */
	const bool seq_ok = (nfrags <= 0xFFU);
	size_t idx = 0;

	memcpy(frame, full, FRAG_HDR_LEN); /* clone tag + UCH template once */

	for (size_t off = 0; off < inner_len; off += chunk, idx++) {
		const size_t span = (inner_len - off < chunk) ? (inner_len - off)
							      : chunk;
		const bool first = (off == 0U);
		const bool last = (off + span >= inner_len);
		uint8_t flags = REMAPPR_UCH_FLAG_RESP;

		if (first) {
			flags |= REMAPPR_UCH_FLAG_FRAG_FIRST;
		}
		if (!last) {
			flags |= REMAPPR_UCH_FLAG_FRAG_MORE;
		}
		frame[FRAG_FLAGS_IX] = flags;
		frame[FRAG_SEQ_IX] = seq_ok ? (uint8_t)idx : 0U;
		frame[FRAG_CNT_IX] = seq_ok ? (uint8_t)nfrags : 0U;
		memcpy(&frame[FRAG_HDR_LEN], &inner[off], span);

		int rc = send(frame, FRAG_HDR_LEN + span);

		if (rc != 0) {
			return rc; /* propagate the first failing send */
		}
	}
	return 0;
}
