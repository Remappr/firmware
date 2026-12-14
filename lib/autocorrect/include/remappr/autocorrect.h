/*
 * Remappr on-device autocorrect — dictionary format + matcher (§5.2-E).
 *
 * REMAPPR_BH_AUTOCORRECT already toggles the engine flag and fires its callback;
 * this is the corrector behind it. Pure C over a caller-owned buffer: no kernel
 * dependency, no allocation, so it unit-tests on native_sim and the dictionary
 * can be used IN PLACE inside the config blob rather than copied to RAM.
 *
 * ---- Dictionary format (v1) --------------------------------------------------
 *
 * A trie over the typo spellings stored REVERSED, because the matcher only ever
 * knows the text typed SO FAR: walking newest-character-first turns "did the
 * user just finish a known typo?" into a plain root-down descent, with no
 * rescanning of the buffer per candidate length.
 *
 * The node taxonomy follows the approach Pascal Getreuer describes for keyboard
 * autocorrection (getreuer.info/posts/keyboards/autocorrection): a reversed
 * trie, 16-bit little-endian offsets from the array start, and — the part that
 * actually buys the space — CHAIN nodes, because the overwhelming majority of
 * trie nodes have exactly one child and deserve one byte, not a link record.
 * This is an independent implementation written from that description; no third-party
 * code is used, and two things differ by necessity:
 *
 *   - the node kind lives in an explicit header byte rather than the top bits of
 *     the first payload byte. That trick needs an alphabet below 0x40 (HID
 *     keycodes); ours is ASCII, where 'a' is 0x61 and would read as a tag.
 *   - a match node may still carry children, so a longer typo can extend a
 *     shorter one ("hte" and "thte" share a suffix once reversed).
 *
 * Every node is byte-aligned and self-describing:
 *
 *   u8  header       bit7 = a typo ends here, bit0 = node kind
 *   if (header & MATCH):
 *     u8  backspaces   characters to delete before typing the replacement
 *     u8  repl_len     replacement length in bytes (0 = delete only)
 *     u8  repl[repl_len]
 *   kind CHAIN (bit0 = 0): a run of single-child links
 *     u8  ch[]         characters, walking BACKWARD, terminated by 0x00.
 *                      The next node begins immediately after the terminator.
 *   kind BRANCH (bit0 = 1): a fan-out
 *     { u8 ch, u16 offset }*   sorted ascending by ch, terminated by ch == 0x00
 *
 * A leaf is simply a BRANCH whose list is empty — one terminator byte.
 *
 * Offsets are absolute from the start of the dictionary, so a node can be shared
 * by several parents (a suffix-compressing encoder gets that for free) and the
 * whole thing stays position-independent. Sorted branch children give a bounded
 * scan with an early exit, and one canonical encoding per dictionary.
 *
 * The dictionary arrives from the HOST inside a config blob, so it is UNTRUSTED:
 * remappr_autocorrect_validate() must pass before any lookup, and the matcher
 * re-checks every bound anyway.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_AUTOCORRECT_H_
#define REMAPPR_AUTOCORRECT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Node header bit marking "a typo ends here". */
#define REMAPPR_AUTOCORRECT_MATCH_BIT 0x80U
/** Node kind, in header bit 0. */
#define REMAPPR_AUTOCORRECT_KIND_MASK  0x01U
#define REMAPPR_AUTOCORRECT_KIND_CHAIN 0x00U
#define REMAPPR_AUTOCORRECT_KIND_BRANCH 0x01U

/**
 * Longest typo the matcher can recognise. Also the size of the typed-character
 * history it keeps, since a typo longer than the history could never be matched
 * — a dictionary entry that exceeds this is rejected at validation rather than
 * silently never firing.
 */
#ifndef REMAPPR_AUTOCORRECT_MAX_TYPO
#define REMAPPR_AUTOCORRECT_MAX_TYPO 24
#endif

/** One fired correction: delete @p backspaces characters, then type @p repl. */
struct remappr_autocorrect_match {
	/** Characters to delete (never exceeds the matched typo's length). */
	uint8_t backspaces;
	/** Replacement bytes, pointing INTO the caller's dictionary buffer. */
	const uint8_t *repl;
	/** Replacement length; 0 means "delete only". */
	uint8_t repl_len;
};

/**
 * Matcher state: the recent typed characters plus the dictionary it walks.
 * Caller-allocated and flat, so an engine can embed it. The dictionary buffer
 * must outlive the matcher (in the config blob it does).
 */
struct remappr_autocorrect {
	const uint8_t *dict;
	size_t dict_len;
	/** Ring of recent characters, newest at (head - 1) mod size. */
	uint8_t hist[REMAPPR_AUTOCORRECT_MAX_TYPO];
	uint8_t head;
	/** Characters currently buffered (saturates at the ring size). */
	uint8_t depth;
};

/**
 * Validate an untrusted dictionary: every offset in range, every node's declared
 * children and replacement inside the buffer, children strictly ascending, and
 * no typo deeper than REMAPPR_AUTOCORRECT_MAX_TYPO. Cycles are rejected
 * implicitly — a child offset must be strictly greater than its parent's, which
 * also makes the format a DAG and bounds the walk.
 *
 * @return true when the dictionary is safe to match against. An empty buffer is
 *         valid and matches nothing, so a board can ship no dictionary.
 */
bool remappr_autocorrect_validate(const uint8_t *dict, size_t len);

/**
 * Bind a validated dictionary and clear the typed history. Passing dict = NULL
 * or len = 0 leaves a matcher that never fires, which is how the feature stays
 * inert until a dictionary is authored.
 */
void remappr_autocorrect_init(struct remappr_autocorrect *ac, const uint8_t *dict,
			      size_t len);

/**
 * Drop the typed history — call at a word boundary, a cursor move, or any event
 * that makes the preceding characters no longer contiguous with the next one.
 * Without it the matcher would happily bridge across a space and "correct" text
 * the user never typed as one word.
 */
void remappr_autocorrect_reset(struct remappr_autocorrect *ac);

/**
 * Feed one typed character and report whether a correction fires.
 *
 * @p ch is a raw byte in the dictionary's own alphabet (the caller maps HID
 * usages to it), so case folding and layout are the caller's policy, not this
 * module's.
 *
 * On a match the LONGEST entry wins: the walk continues past a shorter match so
 * a dictionary can hold both "teh" and a longer phrase ending in it.
 *
 * @return true when @p out was filled. The history is NOT cleared — the caller
 *         applies the correction and then decides (typically reset(), since the
 *         replacement changes what precedes the cursor).
 */
bool remappr_autocorrect_feed(struct remappr_autocorrect *ac, uint8_t ch,
			      struct remappr_autocorrect_match *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_AUTOCORRECT_H_ */
