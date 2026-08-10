/*
 * lib/autocorrect — on-device autocorrect matcher (§5.2-E).
 *
 * See include/remappr/autocorrect.h for the dictionary format. Everything here
 * treats the dictionary as untrusted input: validate() proves the structure once
 * after a config commit, and the matcher still re-checks each bound as it walks,
 * so a blob that slipped through (or flash rot) can misbehave but cannot read
 * outside the buffer.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/autocorrect.h>

#include <string.h>

/* A node's fixed part: header byte, plus the match record when present. */
#define NODE_HDR_LEN 1U
#define MATCH_HDR_LEN 2U /* backspaces + repl_len */
#define CHILD_LEN 3U     /* ch + u16 offset */

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/*
 * Decode one node at @p off. Fills the child-table offset/count and, for a match
 * node, the correction. Returns false if any part of the node would fall outside
 * the dictionary — the single bounds gate every walk goes through.
 */
static bool node_at(const uint8_t *dict, size_t len, size_t off, uint8_t *children,
		    size_t *child_off, struct remappr_autocorrect_match *match,
		    bool *is_match)
{
	if (off >= len) {
		return false;
	}

	uint8_t hdr = dict[off];
	size_t p = off + NODE_HDR_LEN;

	*is_match = (hdr & REMAPPR_AUTOCORRECT_MATCH_BIT) != 0U;
	*children = (uint8_t)(hdr & REMAPPR_AUTOCORRECT_MAX_CHILDREN);

	if (*is_match) {
		if (p + MATCH_HDR_LEN > len) {
			return false;
		}
		uint8_t backspaces = dict[p];
		uint8_t repl_len = dict[p + 1];

		p += MATCH_HDR_LEN;
		if (p + repl_len > len) {
			return false;
		}
		if (match != NULL) {
			match->backspaces = backspaces;
			match->repl = repl_len ? &dict[p] : NULL;
			match->repl_len = repl_len;
		}
		p += repl_len;
	}

	/* The child table must fit whole: a truncated one would be read as
	 * children whose offset bytes are someone else's payload. */
	if (p + (size_t)(*children) * CHILD_LEN > len) {
		return false;
	}
	*child_off = p;
	return true;
}

/* Find @p ch among a node's children. Children are sorted, so stop early. */
static bool child_lookup(const uint8_t *dict, size_t child_off, uint8_t children,
			 uint8_t ch, size_t *next_off)
{
	for (uint8_t i = 0; i < children; i++) {
		const uint8_t *e = &dict[child_off + (size_t)i * CHILD_LEN];

		if (e[0] == ch) {
			*next_off = rd_u16(&e[1]);
			return true;
		}
		if (e[0] > ch) {
			break; /* sorted: no later entry can match */
		}
	}
	return false;
}

/*
 * Recursive structural check. @p depth counts characters consumed so far, which
 * is what bounds a typo's length. Child offsets must strictly increase, so the
 * recursion cannot revisit a node and the depth bound alone terminates it.
 */
static bool validate_node(const uint8_t *dict, size_t len, size_t off, uint8_t depth)
{
	uint8_t children = 0;
	size_t child_off = 0;
	bool is_match = false;

	if (depth > REMAPPR_AUTOCORRECT_MAX_TYPO) {
		return false;
	}
	if (!node_at(dict, len, off, &children, &child_off, NULL, &is_match)) {
		return false;
	}
	/* A match at depth 0 would "correct" the empty string on every keystroke. */
	if (is_match && depth == 0U) {
		return false;
	}

	uint8_t prev = 0;

	for (uint8_t i = 0; i < children; i++) {
		const uint8_t *e = &dict[child_off + (size_t)i * CHILD_LEN];
		size_t next = rd_u16(&e[1]);

		if (i > 0 && e[0] <= prev) {
			return false; /* unsorted or duplicated */
		}
		prev = e[0];

		if (next <= off) {
			return false; /* forward-only keeps the graph acyclic */
		}
		if (!validate_node(dict, len, next, (uint8_t)(depth + 1U))) {
			return false;
		}
	}
	return true;
}

bool remappr_autocorrect_validate(const uint8_t *dict, size_t len)
{
	if (dict == NULL || len == 0U) {
		return true; /* no dictionary: valid, matches nothing */
	}
	return validate_node(dict, len, 0U, 0U);
}

void remappr_autocorrect_init(struct remappr_autocorrect *ac, const uint8_t *dict,
			      size_t len)
{
	if (ac == NULL) {
		return;
	}
	memset(ac, 0, sizeof(*ac));
	ac->dict = (len > 0U) ? dict : NULL;
	ac->dict_len = (dict != NULL) ? len : 0U;
}

void remappr_autocorrect_reset(struct remappr_autocorrect *ac)
{
	if (ac == NULL) {
		return;
	}
	ac->head = 0;
	ac->depth = 0;
}

/* The i-th most recently typed character (0 = newest). */
static uint8_t hist_at(const struct remappr_autocorrect *ac, uint8_t i)
{
	uint8_t idx = (uint8_t)((ac->head + REMAPPR_AUTOCORRECT_MAX_TYPO - 1U - i) %
				REMAPPR_AUTOCORRECT_MAX_TYPO);

	return ac->hist[idx];
}

bool remappr_autocorrect_feed(struct remappr_autocorrect *ac, uint8_t ch,
			      struct remappr_autocorrect_match *out)
{
	if (ac == NULL || out == NULL) {
		return false;
	}

	ac->hist[ac->head] = ch;
	ac->head = (uint8_t)((ac->head + 1U) % REMAPPR_AUTOCORRECT_MAX_TYPO);
	if (ac->depth < REMAPPR_AUTOCORRECT_MAX_TYPO) {
		ac->depth++;
	}

	if (ac->dict == NULL || ac->dict_len == 0U) {
		return false;
	}

	size_t off = 0;
	uint8_t children = 0;
	size_t child_off = 0;
	bool is_match = false;
	bool found = false;
	struct remappr_autocorrect_match best = {0};

	/* Descend the reversed trie over the history, newest character first.
	 * Keep going past a match so a longer entry can win. */
	for (uint8_t i = 0; i < ac->depth; i++) {
		if (!node_at(ac->dict, ac->dict_len, off, &children, &child_off, NULL,
			     &is_match)) {
			break;
		}
		if (!child_lookup(ac->dict, child_off, children, hist_at(ac, i), &off)) {
			break;
		}

		struct remappr_autocorrect_match cand = {0};

		if (!node_at(ac->dict, ac->dict_len, off, &children, &child_off, &cand,
			     &is_match)) {
			break;
		}
		if (is_match) {
			/* Never delete more than the user actually typed: a blob
			 * claiming otherwise would eat text behind the word. */
			uint8_t typed = (uint8_t)(i + 1U);

			if (cand.backspaces > typed) {
				cand.backspaces = typed;
			}
			best = cand;
			found = true;
		}
		if (children == 0U) {
			break;
		}
	}

	if (found) {
		*out = best;
	}
	return found;
}
