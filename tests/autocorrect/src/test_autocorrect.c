/*
 * Autocorrect suite (§5.2-E): the reversed-trie dictionary format (validation of
 * untrusted input) and the matcher (longest-match, history reset, bounds). Pure
 * C, native_sim — the dictionary is a flat byte array, so every case here builds
 * one by hand and the encoder side stays out of the picture.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/autocorrect.h>
#include <zephyr/ztest.h>

/* ---- hand-built dictionaries ---------------------------------------------
 *
 * Typos are stored REVERSED, so "teh" descends 'h' -> 'e' -> 't'. A run of
 * single-child links is one CHAIN node (header 0x00, characters, 0x00), and the
 * node that follows the terminator continues the path — which is the whole
 * point of chains: this dictionary is 12 bytes where per-link records took 18.
 *
 *   off 0 : CHAIN "het"
 *   off 5 : MATCH (bs=3, "the") + empty BRANCH list = leaf
 */
static const uint8_t dict_teh[] = {
	0x00, 'h', 'e', 't', 0x00,               /* chain: h -> e -> t */
	0x81, 0x03, 0x03, 't', 'h', 'e', 0x00,   /* match "the", no children */
};

/*
 * Two entries sharing a suffix, one a continuation of the other: "hte" -> "the"
 * and "thte" -> "that". Reversed they share 'e' -> 't' -> 'h', and the longer
 * one continues past the shorter one's match node — the case that proves the
 * walk does not stop at the first match, and that a match node can carry
 * children (where the published format's leaves are terminal).
 *
 *   off 0 : CHAIN "eth"
 *   off 5 : MATCH (bs=3, "the") + BRANCH ['t' -> 15]
 *   off 15: MATCH (bs=4, "that") + empty BRANCH list
 */
static const uint8_t dict_nested[] = {
	0x00, 'e', 't', 'h', 0x00,                            /* chain e -> t -> h */
	0x81, 0x03, 0x03, 't', 'h', 'e', 't', 0x0F, 0x00, 0x00, /* match + child 't' */
	0x81, 0x04, 0x04, 't', 'h', 'a', 't', 0x00,           /* match "that" */
};

/*
 * The SAME dictionary as the host encoder emits it (client-lib
 * src/config/compilers/remappr/autocorrect.ts, asserted byte-for-byte there).
 * A single continuation is a one-character CHAIN rather than a BRANCH — two
 * bytes smaller, and equally legal — so this pins the decoder against the shape
 * real blobs will actually carry, while dict_nested above keeps the BRANCH shape
 * covered.
 */
static const uint8_t dict_nested_encoded[] = {
	0x00, 'e', 't', 'h', 0x00,                  /* chain e -> t -> h */
	0x80, 0x03, 0x03, 't', 'h', 'e',            /* match "the" ... */
	't', 0x00,                                  /* ... continuing as a chain */
	0x81, 0x04, 0x04, 't', 'h', 'a', 't', 0x00, /* match "that" */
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
	uint8_t bad[] = {0x01, 'h', 0xFF, 0x00, 0x00};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_truncated_branch_entry)
{
	/* A branch entry needs 3 bytes; only 2 follow before the buffer ends. */
	uint8_t bad[] = {0x01, 'h', 0x04};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_unterminated_branch_list)
{
	/* Well-formed entry, but nothing marks the end of the list. */
	uint8_t bad[] = {0x01, 'h', 0x05, 0x00, 0x01};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_unterminated_chain)
{
	/* Chain characters run to the end of the buffer with no terminator. */
	uint8_t bad[] = {0x00, 'h', 'e', 't'};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_empty_chain)
{
	/* A chain consuming no characters is a link that advances nothing — it
	 * would let an encoder build an infinite path out of finite bytes. */
	uint8_t bad[] = {0x00, 0x00, 0x01, 0x00};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_replacement_past_end)
{
	/* Match node claiming an 8-byte replacement with 2 bytes left. */
	uint8_t bad[] = {0x81, 0x03, 0x08, 'a', 'b'};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_backward_offset)
{
	/* A branch pointing at or before its own node would let a crafted blob
	 * build a cycle and walk forever. */
	uint8_t bad[] = {
		0x00, 0x00, 0x00, 0x00,
		0x01, 'h', 0x00, 0x00, 0x00, /* node at 4 pointing back to 0 */
	};

	zassert_false(remappr_autocorrect_validate(&bad[4], sizeof(bad) - 4));
}

ZTEST(autocorrect, test_validate_rejects_unsorted_children)
{
	/* 'z' before 'a' breaks the early-out in the branch scan. */
	uint8_t bad[] = {
		0x01, 'z', 0x08, 0x00, 'a', 0x0A, 0x00, 0x00,
		0x01, 0x00,
		0x01, 0x00,
	};

	zassert_false(remappr_autocorrect_validate(bad, sizeof(bad)));
}

ZTEST(autocorrect, test_validate_rejects_match_at_root)
{
	/* Would "correct" the empty string on every single keystroke. */
	uint8_t bad[] = {0x81, 0x01, 0x01, 'x', 0x00};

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
		0x00, 'x', 0x00,               /* chain: one character */
		0x81, 0x09, 0x01, 'y', 0x00,   /* match claiming 9 backspaces */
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

ZTEST(autocorrect, test_host_encoder_output_decodes)
{
	struct remappr_autocorrect ac;
	struct remappr_autocorrect_match m = {0};

	/* The exact bytes the host encoder emits must validate and match — this is
	 * the cross-check that the two independent implementations of the format
	 * agree, which self-consistent round-tripping on either side cannot show. */
	zassert_true(remappr_autocorrect_validate(dict_nested_encoded,
						  sizeof(dict_nested_encoded)));

	remappr_autocorrect_init(&ac, dict_nested_encoded,
				 sizeof(dict_nested_encoded));
	zassert_true(feed_str(&ac, "hte", &m));
	zassert_equal(m.backspaces, 3);
	zassert_mem_equal(m.repl, "the", 3);

	remappr_autocorrect_reset(&ac);
	zassert_true(feed_str(&ac, "thte", &m));
	zassert_equal(m.backspaces, 4);
	zassert_mem_equal(m.repl, "that", 4, "the longer entry still wins");
}

/*
 * Regression: a DAG whose every branch entry points at the same next node makes
 * the per-path walk exponential — 24 levels of 3-way fan-in is 3^24 visits from
 * a ~300-byte blob, which hung validation (boot / COMMIT). The visit budget must
 * refuse it promptly. Each level: BRANCH {'a','b','c' -> next level}.
 */
ZTEST(autocorrect, test_validate_refuses_exponential_sharing_promptly)
{
	enum { LEVELS = REMAPPR_AUTOCORRECT_MAX_TYPO, LEVEL_LEN = 1 + 3 * 3 + 1 };
	static uint8_t dict[LEVELS * LEVEL_LEN + 2];
	size_t off = 0;

	for (int l = 0; l < LEVELS; l++) {
		uint16_t next = (uint16_t)((l + 1) * LEVEL_LEN);

		dict[off++] = REMAPPR_AUTOCORRECT_KIND_BRANCH;
		for (uint8_t ch = 'a'; ch <= 'c'; ch++) {
			dict[off++] = ch;
			dict[off++] = (uint8_t)(next & 0xFFU);
			dict[off++] = (uint8_t)(next >> 8);
		}
		dict[off++] = 0x00; /* end of list */
	}
	dict[off++] = REMAPPR_AUTOCORRECT_KIND_BRANCH; /* leaf: empty branch */
	dict[off++] = 0x00;

	zassert_false(remappr_autocorrect_validate(dict, off),
		      "exponential sharing must be refused, not walked");
}

ZTEST_SUITE(autocorrect, NULL, NULL, NULL, NULL, NULL);
