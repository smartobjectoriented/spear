/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Sequence comparison: longest matching blocks, edit operations, similarity
 * ratios, unified diffs and closest matches.
 *
 * A matcher compares either two lists of lines or the code points of two
 * strings; every index it reports counts items of that kind (code points for
 * strings: slice with sp_cpslice()). No element is ever treated as junk by a
 * caller-supplied rule; only the automatic rule below applies.
 */

#ifndef SP_DIFFLIB_H
#define SP_DIFFLIB_H

#include <common/sp_coll.h>
#include <common/sp_core.h>
#include <common/sp_str.h>

/** Kind of an edit operation. */

enum sp_diff_tag {
	SP_DIFF_EQUAL,
	SP_DIFF_REPLACE,
	SP_DIFF_DELETE,
	SP_DIFF_INSERT,
};

/** a[a:a+size] equals b[b:b+size]. */

struct sp_diff_match {
	int64_t a;
	int64_t b;
	int64_t size;
};

/** List of matching blocks. */

struct sp_matches {
	struct sp_diff_match *items;
	size_t len;
};

/** How a[i1:i2] becomes b[j1:j2]. */

struct sp_opcode {
	enum sp_diff_tag tag;
	int64_t i1;
	int64_t i2;
	int64_t j1;
	int64_t j2;
};

/** List of edit operations. */

struct sp_opcodes {
	struct sp_opcode *items;
	size_t len;
};

/** Edit operations gathered by change cluster. */

struct sp_opcode_groups {
	struct sp_opcodes *items;
	size_t len;
};

struct sp_matcher;

/**
 * @brief Name of an edit operation.
 *
 * @param tag  Operation kind.
 * @return "equal", "replace", "delete" or "insert".
 */

const char *sp_diff_tag_str(enum sp_diff_tag tag);

/**
 * @brief Matcher over the code points of two strings, with the automatic junk rule.
 *
 * @param a  First string; NULL reads as "".
 * @param b  Second string; NULL reads as "".
 * @return The matcher.
 */

struct sp_matcher *sp_matcher_new(const char *a, const char *b);

/**
 * @brief Matcher over the code points of two strings.
 *
 * With autojunk, an element that makes up more than 1% (plus one) of a second
 * sequence of 200 items or more never starts a match; it can still extend one.
 *
 * @param a         First string; NULL reads as "".
 * @param b         Second string; NULL reads as "".
 * @param autojunk  Apply the automatic junk rule.
 * @return The matcher.
 */

struct sp_matcher *sp_matcher_new_ex(const char *a, const char *b, bool autojunk);

/**
 * @brief Matcher over two lists of strings, compared item by item.
 *
 * @param a         First list; NULL reads as empty.
 * @param b         Second list; NULL reads as empty.
 * @param autojunk  Apply the automatic junk rule.
 * @return The matcher.
 */

struct sp_matcher *sp_matcher_new_lines(const struct sp_strv *a, const struct sp_strv *b,
					bool autojunk);

/**
 * @brief Longest matching block within a[alo:ahi] and b[blo:bhi].
 *
 * Of all maximal blocks, the one that starts earliest in a, and of those the
 * one that starts earliest in b.
 *
 * @param m    Matcher.
 * @param alo  Start in a.
 * @param ahi  End in a; SP_END for its length.
 * @param blo  Start in b.
 * @param bhi  End in b; SP_END for its length.
 * @return The block; (alo, blo, 0) when nothing matches.
 */

struct sp_diff_match sp_matcher_find_longest_match(struct sp_matcher *m, int64_t alo, int64_t ahi,
					      int64_t blo, int64_t bhi);

/**
 * @brief Matching blocks in increasing order, ended by (len(a), len(b), 0).
 *
 * @param m  Matcher.
 * @return The blocks; adjacent blocks are never contiguous.
 */

const struct sp_matches *sp_matcher_get_matching_blocks(struct sp_matcher *m);

/**
 * @brief Edit operations turning a into b.
 *
 * @param m  Matcher.
 * @return The operations, covering both sequences from start to end.
 */

const struct sp_opcodes *sp_matcher_get_opcodes(struct sp_matcher *m);

/**
 * @brief Edit operations by change cluster, with up to n items of context.
 *
 * @param m  Matcher.
 * @param n  Context items kept around each change.
 * @return The groups; none when the sequences are equal.
 */

struct sp_opcode_groups *sp_matcher_get_grouped_opcodes(struct sp_matcher *m, int64_t n);

/**
 * @brief Similarity in [0, 1]: twice the matched items over the total items.
 *
 * @param m  Matcher.
 * @return 1.0 for identical sequences (two empty ones included).
 */

double sp_matcher_ratio(struct sp_matcher *m);

/**
 * @brief Upper bound of the ratio, from the items both sequences hold.
 *
 * @param m  Matcher.
 * @return The bound.
 */

double sp_matcher_quick_ratio(struct sp_matcher *m);

/**
 * @brief Upper bound of the ratio, from the two lengths only.
 *
 * @param m  Matcher.
 * @return The bound.
 */

double sp_matcher_real_quick_ratio(struct sp_matcher *m);

/**
 * @brief Similarity ratio of two strings, code point by code point.
 *
 * @param a  First string.
 * @param b  Second string.
 * @return The ratio of a matcher built with the automatic junk rule.
 */

double sp_ratio(const char *a, const char *b);

/**
 * @brief Unified diff of two lists of lines.
 *
 * Each line keeps its own end of line; lineterm only ends the header and
 * hunk lines. Nothing is produced when the lists are equal.
 *
 * @param a             Old lines.
 * @param b             New lines.
 * @param fromfile      Name in the "---" header; NULL reads as "".
 * @param tofile        Name in the "+++" header; NULL reads as "".
 * @param fromfiledate  Date after the old name, NULL or "" for none.
 * @param tofiledate    Date after the new name, NULL or "" for none.
 * @param n             Lines of context.
 * @param lineterm      End of the control lines; NULL reads as "\n".
 * @return The lines of the diff.
 */

struct sp_strv *sp_unified_diff(const struct sp_strv *a, const struct sp_strv *b,
				const char *fromfile, const char *tofile, const char *fromfiledate,
				const char *tofiledate, int64_t n, const char *lineterm);

/**
 * @brief Unified diff of two texts with three lines of context, as one string.
 *
 * @param before    Old text, split at line boundaries with the ends kept.
 * @param after     New text.
 * @param fromfile  Name in the "---" header.
 * @param tofile    Name in the "+++" header.
 * @return The diff; "" when the texts are equal.
 */

char *sp_unified_diff_text(const char *before, const char *after, const char *fromfile,
			   const char *tofile);

/**
 * @brief The candidates closest to a word, best first.
 *
 * @param word           Word to match.
 * @param possibilities  Candidates.
 * @param n              Maximum number of results, positive.
 * @param cutoff         Minimum ratio in [0, 1] for a candidate to count.
 * @return At most n candidates by decreasing ratio; NULL with a pending error.
 * @exception ValueError when n is not positive or cutoff is outside [0, 1].
 */

struct sp_strv *sp_get_close_matches(const char *word, const struct sp_strv *possibilities,
				     int64_t n, double cutoff);

#endif
