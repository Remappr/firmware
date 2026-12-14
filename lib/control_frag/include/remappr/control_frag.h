/*
 * Remappr universal-control response fragmentation (RUCP §9.2) — emit side.
 *
 * A universal response [0xE2][UCH:8][inner...] that exceeds one transport frame
 * is emitted as a FRAG chain: every fragment is a full [0xE2][UCH] frame whose
 * UCH carries the shared request_id with FRAG_FIRST/FRAG_MORE set; the receiver
 * concatenates the post-UCH inner byte-stream per request_id to rebuild the
 * inner response (whose 6-byte header — including the full data_len — rides at
 * the front of the first fragment).
 *
 * Emit only: the device is never a fragment *receiver* (no verb fragments a
 * request, even relayed through the dongle), so the reassembler lives on the
 * host (tools/control_cli). The per-(transport, target_node, request_id)
 * reassembly bound + 2000 ms timeout of §9.2 are the host's to enforce.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONTROL_FRAG_H_
#define REMAPPR_CONTROL_FRAG_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Emit a complete universal response, fragmenting it across transport frames if
 * it does not fit one (RUCP §9.2).
 *
 * @param full      The complete response buffer: [0xE2][UCH:8][inner resp...].
 * @param full_len  Length of @p full, in bytes (>= 1 + UCH).
 * @param frame_cap Maximum bytes per emitted frame (e.g. 64). Must be > 1 + UCH
 *                  and <= the transport report size.
 * @param send      Transport sink; returns 0 on success, non-zero on failure.
 *
 * If @p full already fits @p frame_cap it is sent verbatim in a single @p send
 * call (no FRAG flags) — so a caller may route every reply through this helper
 * unconditionally; legacy (non-0xE2) and sealed replies, which are always
 * single-frame, pass straight through. An oversized non-universal buffer is
 * rejected with -EMSGSIZE rather than mis-fragmented (it has no UCH to re-stamp).
 *
 * Each fragment re-uses @p full's UCH (version / namespace / request_id /
 * target) with freshly-set flags: RESP on all, FRAG_FIRST on the first,
 * FRAG_MORE on every fragment but the last. The reserved u16 (§4.2) is stamped
 * with the fragment sequence — off 6 = 0-based index, off 7 = total count — so
 * the host reassembler can spot a fragment dropped in transit (a lost middle
 * frame) instead of silently reassembling a truncated response. A single-frame
 * reply leaves the field 0 (reads as before to a legacy receiver).
 *
 * @return 0 when every frame was sent; the first non-zero @p send result if a
 *         send fails (short-circuiting the chain); or a negative errno
 *         (-EINVAL / -EMSGSIZE) on malformed input.
 */
int remappr_control_frag_send(const uint8_t *full, size_t full_len,
			      size_t frame_cap,
			      int (*send)(const uint8_t *frame, size_t len));

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONTROL_FRAG_H_ */
