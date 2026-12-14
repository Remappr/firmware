/*
 * Remappr relay counters: what became of each control frame the dongle relayed
 * to this node (RUCP §6), and of each reply the node sent back.
 *
 * A relayed request can die at many points on the node — before the session
 * opens it, in a full queue, in the dispatcher, or as a reply the dongle never
 * ACKs — and every one of them looks the same to the host: no reply. One
 * counter per outcome tells which point it was.
 *
 * Shared by the link core (lib/radio_link, the RX/TX outcomes), the radio glue
 * (subsys/remappr/radio_link, the queue outcomes) and the control core, which
 * sends the array as the GET_ERROR_COUNTERS relay tail (§20): u16 each,
 * little-endian, in enum order. Free-running since boot, wrapping at 65535 — a
 * host diffs successive reads. New outcomes go at the end, before
 * REMAPPR_RELAY_STAT_COUNT, so the wire order never changes.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RELAY_STATS_H_
#define REMAPPR_RELAY_STATS_H_

#ifdef __cplusplus
extern "C" {
#endif

enum remappr_relay_stat {
	/* Requests (dongle -> node). */
	REMAPPR_RELAY_RX_OK = 0,     /* opened, handed to the device            */
	REMAPPR_RELAY_RX_NOT_LINKED, /* arrived with no live session: dropped   */
	REMAPPR_RELAY_RX_REPLAY,     /* counter equals the last one: dropped as
				      * a duplicate, not counted as abuse      */
	REMAPPR_RELAY_RX_AUTH,       /* failed its MIC: dropped                 */
	REMAPPR_RELAY_RX_BAD,        /* malformed: dropped                      */
	REMAPPR_RELAY_RX_ABUSE,      /* MIC failures hit a §17 limit (10 in 10 s,
				      * or REMAPPR_SESSION_MIC_RUN_MAX in a
				      * row): session torn down and resumed    */
	REMAPPR_RELAY_RX_EVT_FULL,   /* radio event queue full: a received frame
				      * of ANY kind dropped after its HW ACK   */
	REMAPPR_RELAY_RX_Q_FULL,     /* opened, but the request queue was full  */
	/* Replies (node -> dongle). */
	REMAPPR_RELAY_TX_Q_FULL,     /* reply never reached the radio thread    */
	REMAPPR_RELAY_TX_STAGE_FAIL, /* link refused to stage a reply frame     */
	REMAPPR_RELAY_TX_STAGED,     /* reply frame sealed and staged           */
	REMAPPR_RELAY_TX_ACKED,      /* staged frame HW-ACKed by the dongle     */
	REMAPPR_RELAY_TX_RETRY,      /* unACKed frame sent again                */
	REMAPPR_RELAY_TX_GAVE_UP,    /* retries spent: reply dropped            */
	REMAPPR_RELAY_TX_SUPERSEDED, /* unACKed reply dropped by a newer request */
	REMAPPR_RELAY_TX_LINK_LOST,  /* unACKed reply dropped on leaving LINKED */
	REMAPPR_RELAY_STAT_COUNT,
};

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RELAY_STATS_H_ */
