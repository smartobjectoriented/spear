/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class Matcher;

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

/**
 * @brief Name of an edit operation.
 *
 * @param tag  Operation kind.
 * @return "equal", "replace", "delete" or "insert".
 */

const char *sp_diff_tag_str(enum sp_diff_tag tag);

/** Open-addressing table giving each distinct code point a dense id. */

struct cp_ids {
	uint32_t *keys;               /**< Code point plus one; 0 marks a free slot. */
	int32_t *ids;
	size_t cap;
	int32_t count;
};

/** The comparison of two sequences. */

class Matcher {
public:
	bool text;                    /**< Elements are code points, else whole strings. */
	bool autojunk;
	struct cp_ids cps;            /**< Ids of the code points of b. */
	Map *lines;         /**< Ids of the lines of b, stored plus one. */
	int32_t *a;                   /**< Ids of a's elements; -1 when absent from b. */
	int32_t *b;
	int64_t la;
	int64_t lb;
	int32_t nids;
	int64_t *first;               /**< pos[first[id] .. first[id + 1]) are id's places in b. */
	int64_t *pos;
	bool *popular;                /**< Ids the automatic junk rule removed from the index. */
	int32_t *row[2];              /**< Match lengths ending at the previous and current a. */
	int64_t *touched[2];          /**< Entries of each row that are not zero. */
	struct sp_matches *blocks;
	struct sp_opcodes *opcodes;

	/**
	 * @brief Matcher over the code points of two strings, with the automatic junk rule.
	 *
	 * @param a  First string; NULL reads as "".
	 * @param b  Second string; NULL reads as "".
	 * @return The matcher.
	 */

	static Matcher *create(const char *a, const char *b);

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

	static Matcher *new_ex(const char *a, const char *b, bool autojunk);

	/**
	 * @brief Matcher over two lists of strings, compared item by item.
	 *
	 * @param a         First list; NULL reads as empty.
	 * @param b         Second list; NULL reads as empty.
	 * @param autojunk  Apply the automatic junk rule.
	 * @return The matcher.
	 */

	static Matcher *new_lines(const Strv *a, const Strv *b,
					    bool autojunk);

	/**
	 * @brief Longest matching block within a[alo:ahi] and b[blo:bhi].
	 *
	 * Of all maximal blocks, the one that starts earliest in a, and of those the
	 * one that starts earliest in b.
	 *
	 * @param alo  Start in a.
	 * @param ahi  End in a; SP_END for its length.
	 * @param blo  Start in b.
	 * @param bhi  End in b; SP_END for its length.
	 * @return The block; (alo, blo, 0) when nothing matches.
	 */

	struct sp_diff_match find_longest_match(int64_t alo, int64_t ahi, int64_t blo, int64_t bhi);

	/**
	 * @brief Matching blocks in increasing order, ended by (len(a), len(b), 0).
	 *
	 * @return The blocks; adjacent blocks are never contiguous.
	 */

	const struct sp_matches *get_matching_blocks();

	/**
	 * @brief Edit operations turning a into b.
	 *
	 * @return The operations, covering both sequences from start to end.
	 */

	const struct sp_opcodes *get_opcodes();

	/**
	 * @brief Edit operations by change cluster, with up to n items of context.
	 *
	 * @param n  Context items kept around each change.
	 * @return The groups; none when the sequences are equal.
	 */

	struct sp_opcode_groups *get_grouped_opcodes(int64_t n);

	/**
	 * @brief Similarity in [0, 1]: twice the matched items over the total items.
	 *
	 * @return 1.0 for identical sequences (two empty ones included).
	 */

	double ratio();

	/**
	 * @brief Upper bound of the ratio, from the items both sequences hold.
	 *
	 * @return The bound.
	 */

	double quick_ratio();

	/**
	 * @brief Upper bound of the ratio, from the two lengths only.
	 *
	 * @return The bound.
	 */

	double real_quick_ratio();
};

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

Strv *sp_unified_diff(const Strv *a, const Strv *b,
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

Strv *sp_get_close_matches(const char *word, const Strv *possibilities,
				     int64_t n, double cutoff);

#endif
