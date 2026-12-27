/*
 * What the recorder shares with the cluster's members (trace.c, member.c).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef TRACE_INTERNAL_H_
#define TRACE_INTERNAL_H_

/* Add a line to the recording. */
void trace_rec(const char *fmt, ...);

/* On to a whole second, so every run meets the node's polls at one phase. */
void trace_settle(void);

/* member_join() before the recording starts. */
void member_join_quietly(unsigned int member);

#endif /* TRACE_INTERNAL_H_ */
