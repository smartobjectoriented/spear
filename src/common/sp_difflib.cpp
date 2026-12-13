/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Sequence matching after Ratcliff and Obershelp's "gestalt" approach: find
 * the longest contiguous block the two sequences share, then do the same on
 * each side of it.
 *
 * Both sequences are first turned into arrays of small integers, one per
 * distinct element of the second sequence, so that lines and code points go
 * through the same code and comparing two elements is comparing two ints.
 */

#include <common/sp_difflib.h>

/** Open-addressing table giving each distinct code point a dense id. */

struct cp_ids {
	uint32_t *keys;               /**< Code point plus one; 0 marks a free slot. */
	int32_t *ids;
	size_t cap;
	int32_t count;
};

/** Region of both sequences still to be searched for a match. */

struct span {
	int64_t alo;
	int64_t ahi;
	int64_t blo;
	int64_t bhi;
};

/** Candidate of a closest-match search. */

struct scored {
	double score;
	const char *text;
};

/** The comparison of two sequences. */

struct sp_matcher {
	bool text;                    /**< Elements are code points, else whole strings. */
	bool autojunk;
	struct cp_ids cps;            /**< Ids of the code points of b. */
	struct sp_map *lines;         /**< Ids of the lines of b, stored plus one. */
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
};

/**
 * @brief Name of an edit operation.
 *
 * @param tag  Operation kind.
 * @return "equal", "replace", "delete" or "insert".
 */

const char *sp_diff_tag_str(enum sp_diff_tag tag)
{
	switch (tag) {
	case SP_DIFF_EQUAL:
		return "equal";
	case SP_DIFF_REPLACE:
		return "replace";
	case SP_DIFF_DELETE:
		return "delete";
	case SP_DIFF_INSERT:
		return "insert";
	}

	return "";
}

/**
 * @brief Slot of a code point in the id table, or the free slot where it would go.
 *
 * @param t   Table, with at least one free slot.
 * @param cp  Code point.
 * @return The slot index.
 */

static size_t cp_ids_slot(const struct cp_ids *t, uint32_t cp)
{
	size_t mask = t->cap - 1, slot = (cp * 0x9e3779b1U >> 7) & mask;

	while (t->keys[slot] && t->keys[slot] != cp + 1)
		slot = (slot + 1) & mask;

	return slot;
}

/**
 * @brief Id of a code point, optionally assigning the next one.
 *
 * @param t    Table.
 * @param cp   Code point.
 * @param add  Give an id to a code point seen for the first time.
 * @return The id, or -1 when the code point is unknown and add is false.
 */

static int32_t cp_ids_get(struct cp_ids *t, uint32_t cp, bool add)
{
	struct cp_ids old;
	size_t slot, i;

	if (!t->cap) {
		if (!add)
			return -1;

		t->cap = 64;
		t->keys = static_cast<uint32_t*>(sp_alloc_atomic(t->cap * sizeof(*t->keys)));
		t->ids = static_cast<int32_t*>(sp_alloc_atomic(t->cap * sizeof(*t->ids)));
	}

	slot = cp_ids_slot(t, cp);

	if (t->keys[slot])
		return t->ids[slot];

	if (!add)
		return -1;

	if ((size_t)(t->count + 1) * 2 > t->cap) {
		old = *t;
		t->cap = old.cap * 2;
		t->keys = static_cast<uint32_t*>(sp_alloc_atomic(t->cap * sizeof(*t->keys)));
		t->ids = static_cast<int32_t*>(sp_alloc_atomic(t->cap * sizeof(*t->ids)));

		for (i = 0; i < old.cap; i++) {
			if (!old.keys[i])
				continue;

			slot = cp_ids_slot(t, old.keys[i] - 1);
			t->keys[slot] = old.keys[i];
			t->ids[slot] = old.ids[i];
		}

		slot = cp_ids_slot(t, cp);
	}

	t->keys[slot] = cp + 1;
	t->ids[slot] = t->count;

	return t->count++;
}

/**
 * @brief Indexes the second sequence once its elements have their ids.
 *
 * Builds, for each id, the ascending list of its places in b, then applies
 * the automatic junk rule.
 *
 * @param m  Matcher whose b, lb and nids are set.
 */

static void chain_b(struct sp_matcher *m)
{
	int64_t *next, i, ntest;
	int32_t id;

	m->first = static_cast<int64_t*>(sp_alloc_atomic(((size_t)m->nids + 1) * sizeof(*m->first)));
	m->pos = static_cast<int64_t*>(sp_alloc_atomic((size_t)(m->lb ? m->lb : 1) * sizeof(*m->pos)));
	m->popular = static_cast<bool*>(sp_alloc_atomic((size_t)(m->nids ? m->nids : 1) * sizeof(*m->popular)));
	next = static_cast<int64_t*>(sp_alloc_atomic(((size_t)m->nids + 1) * sizeof(*next)));

	for (i = 0; i < m->lb; i++)
		m->first[m->b[i] + 1]++;

	for (id = 0; id < m->nids; id++)
		m->first[id + 1] += m->first[id];

	memcpy(next, m->first, ((size_t)m->nids + 1) * sizeof(*next));

	for (i = 0; i < m->lb; i++)
		m->pos[next[m->b[i]]++] = i;

	if (m->autojunk && m->lb >= 200) {
		ntest = m->lb / 100 + 1;

		for (id = 0; id < m->nids; id++)
			m->popular[id] = m->first[id + 1] - m->first[id] > ntest;
	}
}

/**
 * @brief Sets the second sequence of a text matcher.
 *
 * @param m  Matcher.
 * @param b  String whose code points are the elements.
 */

static void set_b_text(struct sp_matcher *m, const char *b)
{
	const char *p = b ? b : "";
	int64_t n = 0;

	m->b = static_cast<int32_t*>(sp_alloc_atomic((sp_cplen(p) + 1) * sizeof(*m->b)));

	while (*p)
		m->b[n++] = cp_ids_get(&m->cps, sp_utf8_next(&p), true);

	m->lb = n;
	m->nids = m->cps.count;
	chain_b(m);
}

/**
 * @brief Sets the first sequence of a text matcher and forgets cached results.
 *
 * @param m  Matcher.
 * @param a  String whose code points are the elements.
 */

static void set_a_text(struct sp_matcher *m, const char *a)
{
	const char *p = a ? a : "";
	int64_t n = 0;

	m->a = static_cast<int32_t*>(sp_alloc_atomic((sp_cplen(p) + 1) * sizeof(*m->a)));

	while (*p)
		m->a[n++] = cp_ids_get(&m->cps, sp_utf8_next(&p), false);

	m->la = n;
	m->blocks = NULL;
	m->opcodes = NULL;
}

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

struct sp_matcher *sp_matcher_new_ex(const char *a, const char *b, bool autojunk)
{
	struct sp_matcher *m = SP_NEW(struct sp_matcher);

	m->text = true;
	m->autojunk = autojunk;
	set_b_text(m, b);
	set_a_text(m, a);

	return m;
}

/**
 * @brief Matcher over the code points of two strings, with the automatic junk rule.
 *
 * @param a  First string; NULL reads as "".
 * @param b  Second string; NULL reads as "".
 * @return The matcher.
 */

struct sp_matcher *sp_matcher_new(const char *a, const char *b)
{
	return sp_matcher_new_ex(a, b, true);
}

/**
 * @brief Matcher over two lists of strings, compared item by item.
 *
 * @param a         First list; NULL reads as empty.
 * @param b         Second list; NULL reads as empty.
 * @param autojunk  Apply the automatic junk rule.
 * @return The matcher.
 */

struct sp_matcher *sp_matcher_new_lines(const struct sp_strv *a, const struct sp_strv *b,
					bool autojunk)
{
	struct sp_matcher *m = SP_NEW(struct sp_matcher);
	size_t la = a ? a->len : 0, lb = b ? b->len : 0, i;
	const char *line;
	uintptr_t id;

	m->autojunk = autojunk;
	m->lines = sp_map_new();
	m->a = static_cast<int32_t*>(sp_alloc_atomic((la + 1) * sizeof(*m->a)));
	m->b = static_cast<int32_t*>(sp_alloc_atomic((lb + 1) * sizeof(*m->b)));
	m->la = (int64_t)la;
	m->lb = (int64_t)lb;

	for (i = 0; i < lb; i++) {
		line = b->items[i] ? b->items[i] : "";
		id = (uintptr_t)sp_map_get(m->lines, line);

		if (!id) {
			id = (uintptr_t)++m->nids;
			sp_map_set(m->lines, line, (void *)id);
		}

		m->b[i] = (int32_t)id - 1;
	}

	for (i = 0; i < la; i++)
		m->a[i] = (int32_t)(uintptr_t)sp_map_get(m->lines, a->items[i] ? a->items[i] : "") -
			  1;

	chain_b(m);

	return m;
}

/**
 * @brief First place of an id in b that is not before a bound.
 *
 * @param m    Matcher.
 * @param id   Element id.
 * @param blo  Lower bound in b.
 * @return Index into pos; first[id + 1] when every place is before blo.
 */

static int64_t first_place_from(const struct sp_matcher *m, int32_t id, int64_t blo)
{
	int64_t lo = m->first[id], hi = m->first[id + 1], mid;

	while (lo < hi) {
		mid = lo + (hi - lo) / 2;

		if (m->pos[mid] < blo)
			lo = mid + 1;
		else
			hi = mid;
	}

	return lo;
}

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
					      int64_t blo, int64_t bhi)
{
	int64_t besti, bestj, bestsize = 0, i, j, p, end, nprev = 0, ncur, *touched;
	int32_t *prev, *cur, *row, id, k;
	struct sp_diff_match best;

	alo = alo < 0 ? 0 : alo;
	blo = blo < 0 ? 0 : blo;
	ahi = ahi > m->la ? m->la : ahi;
	bhi = bhi > m->lb ? m->lb : bhi;
	besti = alo;
	bestj = blo;

	if (!m->row[0]) {
		for (i = 0; i < 2; i++) {
			m->row[i] = static_cast<int32_t*>(sp_alloc_atomic(((size_t)m->lb + 1) * sizeof(*m->row[i])));
			m->touched[i] =
				static_cast<int64_t*>(sp_alloc_atomic(((size_t)m->lb + 1) * sizeof(*m->touched[i])));
		}
	}

	/*
	 * prev[j] is the length of the longest match ending with a[i-1] and
	 * b[j-1]; cur[j+1] the same for a[i] and b[j]. Only the entries a row
	 * wrote are reset, which keeps a row's cost at the places of one element.
	 */

	prev = m->row[0];
	cur = m->row[1];

	for (i = alo; i < ahi; i++) {
		id = m->a[i];
		ncur = 0;

		if (id >= 0 && !m->popular[id]) {
			end = m->first[id + 1];

			for (p = first_place_from(m, id, blo); p < end; p++) {
				j = m->pos[p];

				if (j >= bhi)
					break;

				k = prev[j] + 1;
				cur[j + 1] = k;
				m->touched[1][ncur++] = j + 1;

				if (k > bestsize) {
					besti = i - k + 1;
					bestj = j - k + 1;
					bestsize = k;
				}
			}
		}

		for (p = 0; p < nprev; p++)
			prev[m->touched[0][p]] = 0;

		row = prev;
		prev = cur;
		cur = row;
		touched = m->touched[0];
		m->touched[0] = m->touched[1];
		m->touched[1] = touched;
		nprev = ncur;
	}

	for (p = 0; p < nprev; p++)
		prev[m->touched[0][p]] = 0;

	/* Elements left out of the index can still lengthen the block on both sides. */

	while (besti > alo && bestj > blo && m->a[besti - 1] == m->b[bestj - 1]) {
		besti--;
		bestj--;
		bestsize++;
	}

	while (besti + bestsize < ahi && bestj + bestsize < bhi &&
	       m->a[besti + bestsize] == m->b[bestj + bestsize])
		bestsize++;

	best.a = besti;
	best.b = bestj;
	best.size = bestsize;

	return best;
}

/**
 * @brief Orders two blocks by start in a, then start in b, then size.
 *
 * @param x  First block.
 * @param y  Second block.
 * @return true when x sorts before or with y.
 */

static bool match_le(const struct sp_diff_match *x, const struct sp_diff_match *y)
{
	if (x->a != y->a)
		return x->a < y->a;

	if (x->b != y->b)
		return x->b < y->b;

	return x->size <= y->size;
}

/**
 * @brief Sorts blocks in place by merging runs of doubling width.
 *
 * @param v  Blocks.
 * @param n  Number of blocks.
 */

static void sort_matches(struct sp_diff_match *v, size_t n)
{
	struct sp_diff_match *tmp = static_cast<sp_diff_match*>(sp_alloc_atomic((n ? n : 1) * sizeof(*tmp)));
	struct sp_diff_match *src = v, *dst = tmp, *swap;
	size_t width, lo, mid, hi, i, j, k;

	for (width = 1; width < n; width *= 2) {
		for (lo = 0; lo < n; lo += 2 * width) {
			mid = lo + width < n ? lo + width : n;
			hi = lo + 2 * width < n ? lo + 2 * width : n;
			i = lo;
			j = mid;

			for (k = lo; k < hi; k++) {
				if (i < mid && (j >= hi || match_le(&src[i], &src[j])))
					dst[k] = src[i++];
				else
					dst[k] = src[j++];
			}
		}

		swap = src;
		src = dst;
		dst = swap;
	}

	if (src != v)
		memcpy(v, src, n * sizeof(*v));
}

/**
 * @brief Appends a block to a growing list.
 *
 * @param list   List.
 * @param cap    Its capacity, updated.
 * @param a      Start in a.
 * @param b      Start in b.
 * @param size   Length.
 */

static void push_match(struct sp_matches *list, size_t *cap, int64_t a, int64_t b, int64_t size)
{
	if (list->len == *cap) {
		*cap = *cap ? *cap * 2 : 16;
		list->items = static_cast<sp_diff_match*>(sp_realloc(list->items, *cap * sizeof(*list->items)));
	}

	list->items[list->len].a = a;
	list->items[list->len].b = b;
	list->items[list->len].size = size;
	list->len++;
}

/**
 * @brief Matching blocks in increasing order, ended by (len(a), len(b), 0).
 *
 * @param m  Matcher.
 * @return The blocks; adjacent blocks are never contiguous.
 */

const struct sp_matches *sp_matcher_get_matching_blocks(struct sp_matcher *m)
{
	struct sp_matches found = { NULL, 0 }, *out;
	size_t found_cap = 0, out_cap = 0, todo_len = 0, todo_cap = 16, n;
	int64_t i1 = 0, j1 = 0, k1 = 0;
	struct span *todo, region;
	struct sp_diff_match x;

	if (m->blocks)
		return m->blocks;

	/* A list of regions left to search stands in for the recursion, which can go deep. */

	todo = static_cast<span*>(sp_alloc_atomic(todo_cap * sizeof(*todo)));
	todo[todo_len++] = (struct span){ 0, m->la, 0, m->lb };

	while (todo_len) {
		region = todo[--todo_len];
		x = sp_matcher_find_longest_match(m, region.alo, region.ahi, region.blo,
						  region.bhi);

		if (!x.size)
			continue;

		push_match(&found, &found_cap, x.a, x.b, x.size);

		if (todo_len + 2 > todo_cap) {
			todo_cap *= 2;
			todo = static_cast<span*>(sp_realloc(todo, todo_cap * sizeof(*todo)));
		}

		if (region.alo < x.a && region.blo < x.b)
			todo[todo_len++] = (struct span){ region.alo, x.a, region.blo, x.b };

		if (x.a + x.size < region.ahi && x.b + x.size < region.bhi)
			todo[todo_len++] =
				(struct span){ x.a + x.size, region.ahi, x.b + x.size, region.bhi };
	}

	sort_matches(found.items, found.len);
	out = SP_NEW(struct sp_matches);

	/* Blocks that touch in both sequences are one block. */

	for (n = 0; n < found.len; n++) {
		x = found.items[n];

		if (i1 + k1 == x.a && j1 + k1 == x.b) {
			k1 += x.size;
			continue;
		}

		if (k1)
			push_match(out, &out_cap, i1, j1, k1);

		i1 = x.a;
		j1 = x.b;
		k1 = x.size;
	}

	if (k1)
		push_match(out, &out_cap, i1, j1, k1);

	push_match(out, &out_cap, m->la, m->lb, 0);
	m->blocks = out;

	return out;
}

/**
 * @brief Appends an operation to a growing list.
 *
 * @param list  List.
 * @param cap   Its capacity, updated.
 * @param tag   Operation kind.
 * @param i1    Start in a.
 * @param i2    End in a.
 * @param j1    Start in b.
 * @param j2    End in b.
 */

static void push_opcode(struct sp_opcodes *list, size_t *cap, enum sp_diff_tag tag, int64_t i1,
			int64_t i2, int64_t j1, int64_t j2)
{
	struct sp_opcode *op;

	if (list->len == *cap) {
		*cap = *cap ? *cap * 2 : 16;
		list->items = static_cast<sp_opcode*>(sp_realloc(list->items, *cap * sizeof(*list->items)));
	}

	op = &list->items[list->len++];
	op->tag = tag;
	op->i1 = i1;
	op->i2 = i2;
	op->j1 = j1;
	op->j2 = j2;
}

/**
 * @brief Edit operations turning a into b.
 *
 * @param m  Matcher.
 * @return The operations, covering both sequences from start to end.
 */

const struct sp_opcodes *sp_matcher_get_opcodes(struct sp_matcher *m)
{
	const struct sp_matches *blocks;
	struct sp_opcodes *out;
	int64_t i = 0, j = 0;
	size_t cap = 0, n;

	if (m->opcodes)
		return m->opcodes;

	blocks = sp_matcher_get_matching_blocks(m);
	out = SP_NEW(struct sp_opcodes);

	for (n = 0; n < blocks->len; n++) {
		const struct sp_diff_match *x = &blocks->items[n];

		if (i < x->a && j < x->b)
			push_opcode(out, &cap, SP_DIFF_REPLACE, i, x->a, j, x->b);
		else if (i < x->a)
			push_opcode(out, &cap, SP_DIFF_DELETE, i, x->a, j, x->b);
		else if (j < x->b)
			push_opcode(out, &cap, SP_DIFF_INSERT, i, x->a, j, x->b);

		i = x->a + x->size;
		j = x->b + x->size;

		if (x->size)
			push_opcode(out, &cap, SP_DIFF_EQUAL, x->a, i, x->b, j);
	}

	m->opcodes = out;

	return out;
}

/**
 * @brief Smaller of two integers.
 *
 * @param x  First value.
 * @param y  Second value.
 * @return The smaller one.
 */

static int64_t min64(int64_t x, int64_t y)
{
	return x < y ? x : y;
}

/**
 * @brief Larger of two integers.
 *
 * @param x  First value.
 * @param y  Second value.
 * @return The larger one.
 */

static int64_t max64(int64_t x, int64_t y)
{
	return x > y ? x : y;
}

/**
 * @brief Closes the group being built and starts an empty one.
 *
 * @param groups  List of groups.
 * @param cap     Its capacity, updated.
 * @param group   Group to append; reset on return.
 * @param gcap    Capacity of the group, reset on return.
 */

static void push_group(struct sp_opcode_groups *groups, size_t *cap, struct sp_opcodes *group,
		       size_t *gcap)
{
	if (groups->len == *cap) {
		*cap = *cap ? *cap * 2 : 8;
		groups->items = static_cast<sp_opcodes*>(sp_realloc(groups->items, *cap * sizeof(*groups->items)));
	}

	groups->items[groups->len++] = *group;
	group->items = NULL;
	group->len = 0;
	*gcap = 0;
}

/**
 * @brief Edit operations by change cluster, with up to n items of context.
 *
 * @param m  Matcher.
 * @param n  Context items kept around each change.
 * @return The groups; none when the sequences are equal.
 */

struct sp_opcode_groups *sp_matcher_get_grouped_opcodes(struct sp_matcher *m, int64_t n)
{
	const struct sp_opcodes *all = sp_matcher_get_opcodes(m);
	struct sp_opcode_groups *groups = SP_NEW(struct sp_opcode_groups);
	struct sp_opcodes group = { NULL, 0 };
	size_t len = all->len ? all->len : 1, cap = 0, gcap = 0, k;
	struct sp_opcode *codes = static_cast<sp_opcode*>(sp_alloc_atomic(len * sizeof(*codes))), *op;
	int64_t nn = n + n, i1, j1;

	if (all->len) {
		memcpy(codes, all->items, len * sizeof(*codes));
	} else {
		codes[0].tag = SP_DIFF_EQUAL;
		codes[0].i2 = 1;
		codes[0].j2 = 1;
	}

	/* Leading and trailing unchanged stretches are cut down to the context. */

	if (codes[0].tag == SP_DIFF_EQUAL) {
		op = &codes[0];
		op->i1 = max64(op->i1, op->i2 - n);
		op->j1 = max64(op->j1, op->j2 - n);
	}

	if (codes[len - 1].tag == SP_DIFF_EQUAL) {
		op = &codes[len - 1];
		op->i2 = min64(op->i2, op->i1 + n);
		op->j2 = min64(op->j2, op->j1 + n);
	}

	for (k = 0; k < len; k++) {
		op = &codes[k];
		i1 = op->i1;
		j1 = op->j1;

		/* A long unchanged stretch ends one group and starts the next. */

		if (op->tag == SP_DIFF_EQUAL && op->i2 - i1 > nn) {
			push_opcode(&group, &gcap, op->tag, i1, min64(op->i2, i1 + n), j1,
				    min64(op->j2, j1 + n));
			push_group(groups, &cap, &group, &gcap);
			i1 = max64(i1, op->i2 - n);
			j1 = max64(j1, op->j2 - n);
		}

		push_opcode(&group, &gcap, op->tag, i1, op->i2, j1, op->j2);
	}

	if (group.len && !(group.len == 1 && group.items[0].tag == SP_DIFF_EQUAL))
		push_group(groups, &cap, &group, &gcap);

	return groups;
}

/**
 * @brief Twice the matches over the total length; 1.0 for two empty sequences.
 *
 * @param matches  Number of matched items.
 * @param length   Sum of both lengths.
 * @return The ratio.
 */

static double calculate_ratio(int64_t matches, int64_t length)
{
	if (length)
		return 2.0 * (double)matches / (double)length;

	return 1.0;
}

/**
 * @brief Similarity in [0, 1]: twice the matched items over the total items.
 *
 * @param m  Matcher.
 * @return 1.0 for identical sequences (two empty ones included).
 */

double sp_matcher_ratio(struct sp_matcher *m)
{
	const struct sp_matches *blocks = sp_matcher_get_matching_blocks(m);
	int64_t matches = 0;
	size_t n;

	for (n = 0; n < blocks->len; n++)
		matches += blocks->items[n].size;

	return calculate_ratio(matches, m->la + m->lb);
}

/**
 * @brief Upper bound of the ratio, from the items both sequences hold.
 *
 * @param m  Matcher.
 * @return The bound.
 */

double sp_matcher_quick_ratio(struct sp_matcher *m)
{
	int64_t *avail = static_cast<int64_t*>(sp_alloc_atomic((size_t)(m->nids ? m->nids : 1) * sizeof(*avail)));
	int64_t matches = 0, i;
	int32_t id;

	/* Both sequences as multisets: an item of a matches while b has copies left. */

	for (id = 0; id < m->nids; id++)
		avail[id] = m->first[id + 1] - m->first[id];

	for (i = 0; i < m->la; i++) {
		id = m->a[i];

		if (id >= 0 && avail[id]-- > 0)
			matches++;
	}

	return calculate_ratio(matches, m->la + m->lb);
}

/**
 * @brief Upper bound of the ratio, from the two lengths only.
 *
 * @param m  Matcher.
 * @return The bound.
 */

double sp_matcher_real_quick_ratio(struct sp_matcher *m)
{
	return calculate_ratio(min64(m->la, m->lb), m->la + m->lb);
}

/**
 * @brief Similarity ratio of two strings, code point by code point.
 *
 * @param a  First string.
 * @param b  Second string.
 * @return The ratio of a matcher built with the automatic junk rule.
 */

double sp_ratio(const char *a, const char *b)
{
	return sp_matcher_ratio(sp_matcher_new(a, b));
}

/**
 * @brief Line range of a hunk header: "start,length", or "start" for one line.
 *
 * @param start  First index of the range.
 * @param stop   Index after the last.
 * @return The range text; an empty range names the line before it.
 */

static char *format_range_unified(int64_t start, int64_t stop)
{
	int64_t beginning = start + 1, length = stop - start;

	if (length == 1)
		return sp_fmt("%lld", (long long)beginning);

	if (!length)
		beginning--;

	return sp_fmt("%lld,%lld", (long long)beginning, (long long)length);
}

/**
 * @brief Appends a slice of lines to a diff, each behind a one-character marker.
 *
 * @param out     Diff being built.
 * @param marker  " ", "-" or "+".
 * @param lines   Source lines.
 * @param lo      First index.
 * @param hi      Index after the last.
 */

static void emit_lines(struct sp_strv *out, const char *marker, const struct sp_strv *lines,
		       int64_t lo, int64_t hi)
{
	int64_t i;

	for (i = lo; i < hi; i++)
		sp_strv_push(out, sp_cat(marker, lines->items[i], NULL));
}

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
				const char *tofiledate, int64_t n, const char *lineterm)
{
	struct sp_opcode_groups *groups =
		sp_matcher_get_grouped_opcodes(sp_matcher_new_lines(a, b, true), n);
	struct sp_strv *out = sp_strv_new();
	const struct sp_opcode *first, *last, *op;
	size_t g, k;

	lineterm = lineterm ? lineterm : "\n";

	for (g = 0; g < groups->len; g++) {
		const struct sp_opcodes *group = &groups->items[g];

		if (g == 0) {
			sp_strv_push(out, sp_cat("--- ", sp_or(fromfile, ""),
						 sp_empty(fromfiledate) ? "" : "\t",
						 sp_or(fromfiledate, ""), lineterm, NULL));
			sp_strv_push(out, sp_cat("+++ ", sp_or(tofile, ""),
						 sp_empty(tofiledate) ? "" : "\t",
						 sp_or(tofiledate, ""), lineterm, NULL));
		}

		first = &group->items[0];
		last = &group->items[group->len - 1];
		sp_strv_push(out, sp_cat("@@ -", format_range_unified(first->i1, last->i2), " +",
					 format_range_unified(first->j1, last->j2), " @@", lineterm,
					 NULL));

		for (k = 0; k < group->len; k++) {
			op = &group->items[k];

			if (op->tag == SP_DIFF_EQUAL) {
				emit_lines(out, " ", a, op->i1, op->i2);
				continue;
			}

			if (op->tag == SP_DIFF_REPLACE || op->tag == SP_DIFF_DELETE)
				emit_lines(out, "-", a, op->i1, op->i2);

			if (op->tag == SP_DIFF_REPLACE || op->tag == SP_DIFF_INSERT)
				emit_lines(out, "+", b, op->j1, op->j2);
		}
	}

	return out;
}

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
			   const char *tofile)
{
	return sp_join("", sp_unified_diff(sp_splitlines(before, true), sp_splitlines(after, true),
					   fromfile, tofile, NULL, NULL, 3, NULL));
}

/**
 * @brief Orders candidates by decreasing score, then by decreasing text.
 *
 * @param x    First candidate.
 * @param y    Second candidate.
 * @param ctx  Unused.
 * @return Negative when x comes first.
 */

static int scored_cmp(const void *x, const void *y, void *ctx)
{
	const struct scored *left = static_cast<const scored*>(x), *right = static_cast<const scored*>(y);

	if (left->score != right->score)
		return left->score > right->score ? -1 : 1;

	return -strcmp(left->text, right->text);
}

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
				     int64_t n, double cutoff)
{
	struct sp_matcher *m;
	struct sp_vec *found;
	struct sp_strv *out;
	struct scored *hit;
	size_t i;

	if (!(n > 0))
		return static_cast<sp_strv*>(sp_raise(&ValueError, "n must be > 0: %lld", (long long)n));

	if (!(0.0 <= cutoff && cutoff <= 1.0))
		return static_cast<sp_strv*>(sp_raise(&ValueError, "cutoff must be in [0.0, 1.0]: %s",
				sp_float_repr(cutoff)));

	m = SP_NEW(struct sp_matcher);
	m->text = true;
	m->autojunk = true;
	set_b_text(m, word);
	found = sp_vec_new();

	for (i = 0; possibilities && i < possibilities->len; i++) {
		set_a_text(m, possibilities->items[i]);

		if (sp_matcher_real_quick_ratio(m) >= cutoff &&
		    sp_matcher_quick_ratio(m) >= cutoff && sp_matcher_ratio(m) >= cutoff) {
			hit = SP_NEW(struct scored);
			hit->score = sp_matcher_ratio(m);
			hit->text = sp_or(possibilities->items[i], "");
			sp_vec_push(found, hit);
		}
	}

	sp_vec_sort(found, scored_cmp, NULL);
	out = sp_strv_new();

	for (i = 0; i < found->len && (int64_t)i < n; i++)
		sp_strv_push(out, SP_VEC_AT(struct scored, found, i)->text);

	return out;
}
