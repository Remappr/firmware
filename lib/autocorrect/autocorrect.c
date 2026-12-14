/*
 * lib/autocorrect — on-device autocorrect matcher (§5.2-E).
 *
 * See lib/autocorrect/include/remappr/autocorrect.h for the dictionary format, including which
 * parts follow Getreuer's published description and which differ. Everything
 * here treats the dictionary as untrusted input: validate() proves the structure
 * once after a config commit, and the matcher still re-checks each bound as it
 * walks, so a blob that slipped through (or flash rot) can misbehave but cannot
 * read outside the buffer.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/autocorrect.h>

#include <string.h>

#define NODE_HDR_LEN 1U
#define MATCH_HDR_LEN 2U    /* backspaces + repl_len */
#define BRANCH_ENTRY_LEN 3U /* ch + u16 offset */

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/*
 * A decoded node: where its payload starts (just past the header and any match
 * record), its kind, and the correction it carries.
 */
struct node {
	size_t payload;
	bool is_chain;
	bool is_match;
	struct remappr_autocorrect_match match;
};

/*
 * Walk position. A walk is either sitting on a node header or part-way through a
 * chain's run of characters — matches can only exist at a node, which is exactly
 * why `in_chain` is tracked rather than synthesizing a header mid-run (the
 * preceding byte is a character, and would decode as some other node kind).
 */
struct cursor {
	size_t off;    /* node header, or the next chain character */
	bool in_chain;
};

/*
 * Decode the fixed part of the node at @p off. Returns false if any of it would
 * fall outside the dictionary — the single bounds gate every walk goes through.
 * The variable-length tail is bounds-checked as it is consumed, since its length
 * is only known by scanning for the terminator.
 */
static bool node_at(const uint8_t *dict, size_t len, size_t off, struct node *out)
{
	if (off >= len) {
		return false;
	}

	uint8_t hdr = dict[off];
	size_t p = off + NODE_HDR_LEN;

	memset(out, 0, sizeof(*out));
	out->is_match = (hdr & REMAPPR_AUTOCORRECT_MATCH_BIT) != 0U;
	out->is_chain = (hdr & REMAPPR_AUTOCORRECT_KIND_MASK) ==
			REMAPPR_AUTOCORRECT_KIND_CHAIN;

	if (out->is_match) {
		if (p + MATCH_HDR_LEN > len) {
			return false;
		}
		uint8_t backspaces = dict[p];
		uint8_t repl_len = dict[p + 1];

		p += MATCH_HDR_LEN;
		if (p + repl_len > len) {
			return false;
		}
		out->match.backspaces = backspaces;
		out->match.repl = repl_len ? &dict[p] : NULL;
		out->match.repl_len = repl_len;
		p += repl_len;
	}

	if (p >= len) {
		return false; /* every node has at least a terminator byte */
	}
	out->payload = p;
	return true;
}

/* Consume the chain character at @p pos, advancing the cursor past it. */
static bool chain_step(const uint8_t *dict, size_t len, size_t pos, uint8_t ch,
		       struct cursor *cur)
{
	if (pos >= len || dict[pos] == 0U || dict[pos] != ch) {
		return false;
	}
	pos++;
	if (pos >= len) {
		return false;
	}
	if (dict[pos] == 0U) {
		/* Run consumed: the next node begins after the terminator. */
		cur->off = pos + 1U;
		cur->in_chain = false;
		return (cur->off < len);
	}
	cur->off = pos;
	cur->in_chain = true;
	return true;
}

/*
 * Follow @p ch from the current position. BRANCH entries are sorted, so a miss
 * stops early; the list is tiny (an alphabet slice, not the alphabet).
 */
static bool step(const uint8_t *dict, size_t len, struct cursor *cur, uint8_t ch)
{
	if (cur->in_chain) {
		return chain_step(dict, len, cur->off, ch, cur);
	}

	struct node n;

	if (!node_at(dict, len, cur->off, &n)) {
		return false;
	}
	if (n.is_chain) {
		return chain_step(dict, len, n.payload, ch, cur);
	}

	for (size_t p = n.payload; p + BRANCH_ENTRY_LEN <= len; p += BRANCH_ENTRY_LEN) {
		uint8_t entry_ch = dict[p];

		if (entry_ch == 0U) {
			return false; /* end of list */
		}
		if (entry_ch == ch) {
			size_t next = rd_u16(&dict[p + 1]);

			if (next >= len) {
				return false;
			}
			cur->off = next;
			cur->in_chain = false;
			return true;
		}
		if (entry_ch > ch) {
			return false; /* sorted: no later entry can match */
		}
	}
	return false;
}

/*
 * Recursive structural check. @p depth counts characters consumed so far, which
 * bounds a typo's length. Branch offsets must strictly increase relative to the
 * node they leave, so the recursion cannot revisit a node ON ONE PATH and the
 * depth bound terminates it.
 *
 * Shared nodes (a DAG) are re-walked once per path that reaches them, though, so
 * a crafted blob — every branch entry pointing at the same next node, two dozen
 * levels deep — would cost 2^24 (or k^24) visits and hang the boot / COMMIT path.
 * @p budget caps the total visits; a real dictionary's walk is bounded by its
 * expanded trie, far below the cap (see remappr_autocorrect_validate()).
 */
static bool validate_node(const uint8_t *dict, size_t len, size_t off, uint8_t depth,
			  size_t *budget)
{
	struct node n;

	if (*budget == 0U) {
		return false; /* pathological sharing: refuse rather than hang */
	}
	(*budget)--;
	if (depth > REMAPPR_AUTOCORRECT_MAX_TYPO) {
		return false;
	}
	if (!node_at(dict, len, off, &n)) {
		return false;
	}
	/* A match at depth 0 would "correct" the empty string on every keystroke. */
	if (n.is_match && depth == 0U) {
		return false;
	}

	if (n.is_chain) {
		size_t p = n.payload;
		uint8_t used = depth;

		while (p < len && dict[p] != 0U) {
			used++;
			if (used > REMAPPR_AUTOCORRECT_MAX_TYPO) {
				return false;
			}
			p++;
		}
		if (p >= len) {
			return false; /* unterminated run */
		}
		if (used == depth) {
			return false; /* empty chain: a link that consumes nothing */
		}
		/* The node after the terminator continues the same path. */
		return validate_node(dict, len, p + 1U, used, budget);
	}

	uint8_t prev = 0;

	for (size_t p = n.payload;; p += BRANCH_ENTRY_LEN) {
		if (p >= len) {
			return false; /* unterminated list */
		}
		if (dict[p] == 0U) {
			return true; /* end of list: node is well formed */
		}
		if (p + BRANCH_ENTRY_LEN > len) {
			return false; /* truncated entry */
		}

		uint8_t ch = dict[p];
		size_t next = rd_u16(&dict[p + 1]);

		if (prev != 0U && ch <= prev) {
			return false; /* unsorted or duplicated */
		}
		prev = ch;

		if (next <= off) {
			return false; /* forward-only keeps the graph acyclic */
		}
		if (!validate_node(dict, len, next, (uint8_t)(depth + 1U), budget)) {
			return false;
		}
	}
}

bool remappr_autocorrect_validate(const uint8_t *dict, size_t len)
{
	if (dict == NULL || len == 0U) {
		return true; /* no dictionary: valid, matches nothing */
	}
	/* The walk visits each root-path prefix of the expanded trie once, and a
	 * path is at most MAX_TYPO + 1 nodes: a genuine dictionary (suffix-shared
	 * or not) stays far below len * (MAX_TYPO + 1) visits, while a hostile one
	 * is held to that linear bound instead of an exponential walk. */
	size_t budget = len * (REMAPPR_AUTOCORRECT_MAX_TYPO + 1U);

	return validate_node(dict, len, 0U, 0U, &budget);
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

	struct cursor cur = {.off = 0U, .in_chain = false};
	bool found = false;
	struct remappr_autocorrect_match best = {0};

	/* Descend the reversed trie over the history, newest character first.
	 * Keep going past a match so a longer entry can win. */
	for (uint8_t i = 0; i < ac->depth; i++) {
		struct node n;

		if (!step(ac->dict, ac->dict_len, &cur, hist_at(ac, i))) {
			break;
		}
		if (cur.in_chain) {
			continue; /* mid-run: a match can only sit on a node */
		}
		if (!node_at(ac->dict, ac->dict_len, cur.off, &n)) {
			break;
		}
		if (n.is_match) {
			/* Never delete more than the user actually typed: a blob
			 * claiming otherwise would eat text behind the word. */
			uint8_t typed = (uint8_t)(i + 1U);

			best = n.match;
			if (best.backspaces > typed) {
				best.backspaces = typed;
			}
			found = true;
		}
	}

	if (found) {
		*out = best;
	}
	return found;
}
