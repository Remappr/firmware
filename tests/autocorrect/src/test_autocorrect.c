/*
 * Autocorrect suite (§5.2-E): the reversed-trie dictionary format (validation of
 * untrusted input) and the matcher (longest-match, history reset, bounds). Pure
 * C, native_sim — the dictionary is a flat byte array, so every case here builds
 * one by hand and the encoder side stays out of the picture.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/autocorrect.h>
#include <zephyr/ztest.h>

/* ---- hand-built dictionaries ---------------------------------------------
 *
 * Typos are stored REVERSED, so "teh" descends 'h' -> 'e' -> 't'. Offsets are
 * absolute from byte 0. Layout of the one used by most cases below:
 *
 *   off 0 : root, 1 child   'h' -> 4
 *   off 4 : 1 child         'e' -> 8
 *   off 8 : 1 child         't' -> 12
 *   off 12: MATCH backspaces=3 repl="the", no children
 */
static const uint8_t dict_teh[] = {
	0x01, 'h', 0x04, 0x00,             /* root */
	0x01, 'e', 0x08, 0x00,             /* h */
	0x01, 't', 0x0C, 0x00,             /* e */
	0x80, 0x03, 0x03, 't', 'h', 'e',   /* t: match, delete 3, type "the" */
};

/*
 * Two entries sharing a suffix, one a continuation of the other: "hte" -> "the"
 * and "thte" -> "that". Reversed they share 'e' -> 't' -> 'h', and the longer
 * one continues past the shorter one's match node — the case that proves the
 * walk does not stop at the first match.
 *
 *   off 0 : root, 1 child     'e' -> 4
 *   off 4 : 1 child           't' -> 8
 *   off 8 : 1 child           'h' -> 12
 *   off 12: MATCH bs=3 repl="the", 1 child 't' -> 21
 *   off 21: MATCH bs=4 repl="that", no children
 */
static const uint8_t dict_nested[] = {
	0x01, 'e', 0x04, 0x00,                    /* root */
	0x01, 't', 0x08, 0x00,                    /* e */
	0x01, 'h', 0x0C, 0x00,                    /* t */
	0x81, 0x03, 0x03, 't', 'h', 'e',          /* h: match "the" ... */
	't', 0x15, 0x00,                          /*    ... and a child 't' */
	0x80, 0x04, 0x04, 't', 'h', 'a', 't',     /* t: match "that" */
};

/** Feed a whole string, returning true if the LAST character fired a match. */
static bool feed_str(struct remappr_autocorrect *ac, const char *s,
		     struct remappr_autocorrect_match *out)
{
	bool hit = false;

	for (const char *p = s; *p != '\0'; p++) {
		hit = remappr_autocorrect_feed(ac, (uint8_t)*p, out);
	}
	return hit;
}

/* ---- validation ---------------------------------------------------------- */

ZTEST(autocorrect, test_validate_accepts_wellformed)
{
	zassert_true(remappr_autocorrect_validate(dict_teh, sizeof(dict_teh)));
	zassert_true(remappr_autocorrect_validate(dict_nested, sizeof(dict_nested)));
}

ZTEST(autocorrect, test_validate_accepts_empty)
{
	/* A board with no dictionary is valid and simply never corrects. */
	zassert_true(remappr_autocorrect_validate(NULL, 0));
}

ZTEST(autocorrect, test_validate_rejects_offset_past_end)
{
	uint8_t bad[] = {0x01, 'h', 0xFF, 0x00};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_truncated_child_table)
{
	/* Claims two children but only one entry's worth of bytes follows. */
	uint8_t bad[] = {0x02, 'h', 0x04, 0x00};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_replacement_past_end)
{
	/* Match node claiming an 8-byte replacement with 2 bytes left. */
	uint8_t bad[] = {0x80, 0x03, 0x08, 'a', 'b'};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_backward_offset)
{
	/* A child pointing at or before its parent would let a crafted blob
	 * build a cycle and walk forever. */
	uint8_t bad[] = {
		0x00, 0x00, 0x00, 0x00,
		0x01, 'h', 0x00, 0x00, /* node at 4 pointing back to 0 */
	};

	zassert_false(remappr_autocorrect_validate(&bad[4], sizeof(bad) - 4));
}

ZTEST(autocorrect, test_validate_rejects_unsorted_children)
{
	/* 'z' before 'a' breaks the early-out in the child scan. */
	uint8_t bad[] = {
		0x02, 'z', 0x07, 0x00, 'a', 0x08, 0x00,
		0x00, 0x00,
	};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_match_at_root)
{
	/* Would "correct" the empty string on every single keystroke. */
	uint8_t bad[] = {0x80, 0x01, 0x01, 'x'};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

/* ---- matching ------------------------------------------------------------ */

ZTEST(autocorrect, test_match_fires_on_last_character)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};

	remappr_autocorrect_init(&ac, dict_teh, sizeof(dict_teh));

	zassert_false(remappr_autocorrect_feed(&ac, 't', &m), "no match mid-word");
	zassert_false(remappr_autocorrect_feed(&ac, 'e', &m), "no match mid-word");
	zassert_true(remappr_autocorrect_feed(&ac, 'h', &m), "typo completed");
	zassert_equal(m.backspaces, 3, "deletes the typo");
	zassert_equal(m.repl_len, 3, "replacement length");
	zassert_mem_equal(m.repl, "the", 3, "replacement text");
}

ZTEST(autocorrect, test_match_inside_longer_typing)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};

	/* The typo need not start the buffer — "xteh" still ends in "teh". */
	remappr_autocorrect_init(&ac, dict_teh, sizeof(dict_teh));
	zassert_true(feed_str(&ac, "xteh", &m));
	zassert_equal(m.backspaces, 3);
}

ZTEST(autocorrect, test_no_match_when_prefix_differs)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};

	remappr_autocorrect_init(&ac, dict_teh, sizeof(dict_teh));
	zassert_false(feed_str(&ac, "the", &m), "correct spelling is left alone");
}

ZTEST(autocorrect, test_longest_match_wins)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};

	remappr_autocorrect_init(&ac, dict_nested, sizeof(dict_nested));

	/* "hte" alone hits the shorter entry ... */
	zassert_true(feed_str(&ac, "hte", &m));
	zassert_equal(m.backspaces, 3);
	zassert_mem_equal(m.repl, "the", 3);

	/* ... and "thte" must take the longer one, not stop at the first match. */
	remappr_autocorrect_reset(&ac);
	zassert_true(feed_str(&ac, "thte", &m));
	zassert_equal(m.backspaces, 4);
	zassert_mem_equal(m.repl, "that", 4);
}

ZTEST(autocorrect, test_reset_breaks_the_history)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};

	remappr_autocorrect_init(&ac, dict_teh, sizeof(dict_teh));
	zassert_false(remappr_autocorrect_feed(&ac, 't', &m));
	zassert_false(remappr_autocorrect_feed(&ac, 'e', &m));

	/* A word boundary happened: 'h' must no longer complete "teh". */
	remappr_autocorrect_reset(&ac);
	zassert_false(remappr_autocorrect_feed(&ac, 'h', &m),
		      "history must not bridge a reset");
}

ZTEST(autocorrect, test_no_dictionary_never_fires)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};

	remappr_autocorrect_init(&ac, NULL, 0);
	zassert_false(feed_str(&ac, "teh", &m));
}

ZTEST(autocorrect, test_backspaces_clamped_to_typed_length)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};
	/* One character deep but claiming 9 backspaces: a blob must not be able
	 * to eat text the user typed before this word. */
	const uint8_t greedy[] = {
		0x01, 'x', 0x04, 0x00,
		0x80, 0x09, 0x01, 'y',
	};

	zassert_true(remappr_autocorrect_validate(greedy, sizeof(greedy)));
	remappr_autocorrect_init(&ac, greedy, sizeof(greedy));
	zassert_true(remappr_autocorrect_feed(&ac, 'x', &m));
	zassert_equal(m.backspaces, 1, "clamped to what was actually typed");
}

ZTEST(autocorrect, test_history_wraps_without_false_match)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};

	remappr_autocorrect_init(&ac, dict_teh, sizeof(dict_teh));

	/* Overrun the ring several times over, then complete the typo: the ring
	 * arithmetic must still address the newest characters. */
	for (int i = 0; i < REMAPPR_AUTOCORRECT_MAX_TYPO * 3; i++) {
		zassert_false(remappr_autocorrect_feed(&ac, 'z', &m));
	}
	zassert_true(feed_str(&ac, "teh", &m));
	zassert_equal(m.backspaces, 3);
}

ZTEST_SUITE(autocorrect, NULL, NULL, NULL, NULL, NULL);
