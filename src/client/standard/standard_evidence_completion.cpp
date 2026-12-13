/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Atomic retrieval, then a bounded walk to evidence it is incomplete without:
 * the primary hits keep their order and places, and a few companions reached
 * along a relation the document itself states are offered after them.
 */

#include <client/standard/standard_evidence_completion.h>

#include <math.h>

#include <client/normative/normative_claims.h>
#include <client/normative/provision_identity.h>
#include <common/sp.h>
#include <common/sp_re.h>
#include <client/standard/standard_retrieval.h>

/**
 * @brief Counts the tokens of a text.
 *
 * @param text  Text to split.
 * @return A dict of term to count, in order of first occurrence.
 */

static sp_val *counter_of(const char *text)
{
	struct sp_strv *tokens = standard_retrieval_tokenize(text);
	sp_val *counts = spv_dict();
	size_t i;

	for (i = 0; i < tokens->len; i++)
		spv_set_int(counts, tokens->items[i], spv_get_int(counts, tokens->items[i], 0) + 1);

	return counts;
}

/**
 * @brief Indexes a set of documents.
 *
 * @param documents  Text of each document; NULL reads as empty.
 * @return The scorer.
 */

struct bm25 *bm25_new(const struct sp_strv *documents)
{
	struct bm25 *self = SP_NEW(struct bm25);
	int64_t total = 0;
	size_t i;

	self->terms = spv_list();
	self->frequency = spv_dict();
	self->lengths = spv_list();

	for (i = 0; documents && i < documents->len; i++) {
		sp_val *counts = counter_of(sp_or(documents->items[i], ""));
		int64_t length = 0;
		const char *term;
		sp_val *count;

		spv_append(self->terms, counts);

		SPV_DICT_FOREACH(counts, term, count) {
			spv_set_int(self->frequency, term,
				    spv_get_int(self->frequency, term, 0) + 1);
			length += spv_as_int(count, 0);
		}

		spv_append(self->lengths, spv_int(length));
		total += length;
	}

	self->average = spv_len(self->lengths) ? (double)total / (double)spv_len(self->lengths)
					       : 0.0;

	return self;
}

/**
 * @brief Scores one document against the terms of a query.
 *
 * @param self         Scorer.
 * @param query_terms  Tokens of the query.
 * @param index        Position of the document among those indexed.
 * @return The BM25 score; 0.0 when no term occurs in the document.
 * @exception IndexError when @p index names no document; test sp_err().
 */

double bm25_score(const struct bm25 *self, const struct sp_strv *query_terms, int64_t index)
{
	int64_t documents = (int64_t)spv_len(self->terms);
	double total = 0.0, length, average;
	sp_val *terms;
	size_t i;

	if (index < 0)
		index += documents;

	if (index < 0 || index >= documents) {
		sp_raise(&IndexError, "list index out of range");
		return 0.0;
	}

	length = (double)spv_as_int(spv_at(self->lengths, index), 0);
	terms = spv_at(self->terms, index);
	average = self->average ? self->average : 1;

	for (i = 0; i < query_terms->len; i++) {
		int64_t count = spv_get_int(terms, query_terms->items[i], 0);
		int64_t n;
		double idf;

		if (!count)
			continue;

		n = spv_get_int(self->frequency, query_terms->items[i], 0);
		idf = log(1 + ((double)(documents - n) + 0.5) / ((double)n + 0.5));
		total += idf * (double)count * (STANDARD_EVIDENCE_COMPLETION_K1 + 1) /
			 ((double)count + STANDARD_EVIDENCE_COMPLETION_K1 *
						  (1 - STANDARD_EVIDENCE_COMPLETION_B_PARAM +
						   STANDARD_EVIDENCE_COMPLETION_B_PARAM * length /
							   average));
	}

	return total;
}

/**
 * @brief Gives what a unit contributes to its container's ranking text.
 *
 * The caption and column headers of the grid the unit came out of, when the
 * unit dict records one, then its text.
 *
 * @param unit  Unit dict.
 * @return The text to rank the unit by.
 */

static char *searchable(const sp_val *unit)
{
	struct sp_strv *parts = sp_strv_new();
	sp_val *structure = spv_get(unit, "table_structure"), *column;
	const char *caption;

	if (spv_is_dict(structure)) {
		caption = spv_str_or(spv_get(structure, "caption"), "");

		if (*caption)
			sp_strv_push(parts, caption);

		SPV_LIST_FOREACH(spv_get(structure, "columns"), column) {
			if (spv_truthy(column))
				sp_strv_push(parts, spv_as_str(column));
		}
	}

	sp_strv_push(parts, spv_str_or(spv_get(unit, "text"), ""));

	return sp_join(" ", parts);
}

/**
 * @brief Gives the relations, ordered by how much the document is claiming.
 *
 * A citation is the document saying outright that one provision bears on
 * another. An adjacent declaration under the same immediate parent is the
 * document's own ordering of a subject. A field name shared between a table
 * row and a provision is that row's own designation being discussed. A field
 * name shared between two arbitrary provisions is the weakest, and is last.
 *
 * @return EXPLICIT_REFERENCE, DECLARATION_SIBLING, TABLE_IDENTIFIER and
 *         SHARED_IDENTIFIER, in that order; shared, never modified.
 */

const struct sp_strv *standard_evidence_completion_priority(void)
{
	static struct sp_strv *priority;

	if (!priority)
		priority = sp_strv_of(STANDARD_EVIDENCE_COMPLETION_EXPLICIT_REFERENCE,
				      STANDARD_EVIDENCE_COMPLETION_DECLARATION_SIBLING,
				      STANDARD_EVIDENCE_COMPLETION_TABLE_IDENTIFIER,
				      STANDARD_EVIDENCE_COMPLETION_SHARED_IDENTIFIER, NULL);

	return priority;
}

/**
 * @brief Gives the place of a relation in the priority order.
 *
 * @param relation  One of the relation names.
 * @return Its index; 0 is the strongest.
 */

static int64_t priority_of(const char *relation)
{
	return (int64_t)sp_strv_index(standard_evidence_completion_priority(), relation);
}

/**
 * @brief Gives the pattern of a printed reference to a table.
 *
 * @return The compiled pattern.
 */

static struct sp_re *table_reference(void)
{
	return sp_re_compile("\\bTable\\s+(\\d+(?:[.\\-]\\d+)*)", SP_RE_I);
}

/**
 * @brief Gives the field-shaped names of a text, by the extractor the guards use.
 *
 * @param text  Text to scan; NULL reads as "".
 * @return The names as written, without duplicates, in order of occurrence.
 */

static struct sp_strv *identifiers(const char *text)
{
	struct sp_strv *found = normative_claims_identifier_findall(sp_or(text, ""));
	struct sp_set *seen = sp_set_new();
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = 0; found && i < found->len; i++) {
		const char *token = found->items[i];

		if (sp_set_has(normative_claims_not_identifiers(), sp_upper(token)))
			continue;

		if (sp_set_add(seen, token))
			sp_strv_push(out, token);
	}

	return out;
}

/**
 * @brief Gives one spelling of a name for comparison.
 *
 * @param token  Name as written.
 * @return The name in lower case, without hyphens, underscores or whitespace.
 */

static char *normalise(const char *token)
{
	return sp_lower(sp_re_sub_p("[-_\\s]", 0, "", token, 0));
}

/**
 * @brief Adds a source id to the set a map holds under a key.
 *
 * @param map     Key to struct sp_set *.
 * @param key     Key.
 * @param source  Source id to add.
 */

static void map_set_add(struct sp_map *map, const char *key, const char *source)
{
	struct sp_set *set = static_cast<struct sp_set*>(sp_map_get(map, key));

	if (!set) {
		set = sp_set_new();
		sp_map_set(map, key, set);
	}

	sp_set_add(set, source);
}

/** @brief A declaration awaiting its place among its siblings. */

struct declaration {
	const char *section;
	const char *source;
	int64_t position;
};

/**
 * @brief Orders declarations by section, then unit position, then source id.
 *
 * @param a    First declaration.
 * @param b    Second declaration.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_declaration(const void *a, const void *b, void *ctx)
{
	const struct declaration *x = static_cast<const struct declaration*>(a), *y = static_cast<const struct declaration*>(b);
	int c = strcmp(sp_or(x->section, ""), sp_or(y->section, ""));

	if (c)
		return c;

	if (x->position != y->position)
		return x->position < y->position ? -1 : 1;

	return strcmp(x->source, y->source);
}

/**
 * @brief Builds the graph of a corpus.
 *
 * @param units  List of unit dicts, each with a "source_id".
 * @return The graph; NULL with a pending error on failure.
 * @exception KeyError when a unit has no "source_id".
 */

struct relation_graph *relation_graph_new(const sp_val *units)
{
	struct relation_graph *self = SP_NEW(struct relation_graph);
	struct sp_vec *records, *declarations = sp_vec_new();
	const char *source;
	sp_val *unit;
	size_t i, j;

	self->units = spv_dict();
	self->records = sp_map_new();
	self->by_identity = sp_map_new();
	self->by_identifier = sp_map_new();
	self->is_row = sp_set_new();
	self->siblings = sp_map_new();

	SPV_LIST_FOREACH(units, unit) {
		if (!spv_has(unit, "source_id"))
			return static_cast<struct relation_graph*>(sp_raise(&KeyError, "'source_id'"));

		spv_set(self->units, spv_get_str(unit, "source_id"), unit);
	}

	records = provision_identity_records_for_units(units, NULL);

	if (!records)
		return NULL;

	for (i = 0; i < records->len; i++) {
		struct provision_record *record = static_cast<struct provision_record*>(records->items[i]);
		const struct provision_identity_key *key = record->key;
		struct sp_vec *list = static_cast<struct sp_vec*>(sp_map_get(self->records, record->source_id));

		if (!list) {
			list = sp_vec_new();
			sp_map_set(self->records, record->source_id, list);
		}

		sp_vec_push(list, record);

		if (key->type == PROVISION_IDENTITY_KEY_PROVISION && provision_key_of(key)->ordinal) {
			map_set_add(self->by_identity, provision_identity_key_str(key),
				    record->source_id);

			if (sp_streq(record->declaration_status, PROVISION_IDENTITY_DECLARATION)) {
				struct declaration *item = SP_NEW(struct declaration);

				item->section = key->section;
				item->source = record->source_id;
				sp_vec_push(declarations, item);
			}
		} else if (key->type == PROVISION_IDENTITY_KEY_TABLE_ROW) {
			const struct table_row_key *row = table_row_key_of(key);

			map_set_add(self->by_identity,
				    sp_fmt("TableRow %s:%lld", row->table, (long long)row->row),
				    record->source_id);
			map_set_add(self->by_identity, sp_fmt("Table %s", row->table),
				    record->source_id);
			sp_set_add(self->is_row, record->source_id);
		}
	}

	SPV_DICT_FOREACH(self->units, source, unit) {
		struct sp_strv *tokens = identifiers(spv_str_or(spv_get(unit, "text"), ""));

		for (j = 0; j < tokens->len; j++)
			map_set_add(self->by_identifier, normalise(tokens->items[j]), source);
	}

	/*
	 * Declarations under one immediate structural parent, in document
	 * order. Only the neighbours on either side become edges: a section is
	 * not a claim that everything in it is related.
	 */

	for (i = 0; i < declarations->len; i++) {
		struct declaration *item = static_cast<struct declaration*>(declarations->items[i]);

		item->position = spv_get_int(spv_get(self->units, item->source), "unit_position", 0);
	}

	sp_vec_sort(declarations, cmp_declaration, NULL);

	for (i = 0; i < declarations->len; i++) {
		const struct declaration *item = static_cast<const struct declaration*>(declarations->items[i]);
		struct sp_strv *row = static_cast<struct sp_strv*>(sp_map_get(self->siblings, item->section));

		if (!row) {
			row = sp_strv_new();
			sp_map_set(self->siblings, item->section, row);
		}

		sp_strv_push(row, item->source);
	}

	return self;
}

/**
 * @brief Gives the units a unit cites by provision label or by table number.
 *
 * @param self  Graph.
 * @param unit  Unit dict.
 * @return Source ids of the cited units.
 */

static struct sp_set *cited(const struct relation_graph *self, const sp_val *unit)
{
	const char *text = spv_str_or(spv_get(unit, "text"), "");
	struct sp_set *found = sp_set_new();
	struct sp_vec *labels = provision_identity_labels_in(text);
	struct sp_vec *tables = sp_re_finditer(table_reference(), text);
	size_t i;

	for (i = 0; labels && i < labels->len; i++) {
		const struct provision_identity_label *label = static_cast<const struct provision_identity_label*>(labels->items[i]);
		char *printed = sp_slice(text, (int64_t)label->start, (int64_t)label->end);
		struct sp_set *hits;

		/* The ordinal as printed: a leading zero names no declared key. */

		hits = static_cast<struct sp_set*>(sp_map_get(self->by_identity,
				  sp_fmt("%s %s-%s", label->kind, label->section,
					 printed + sp_rfind(printed, "-") + 1)));

		if (hits)
			sp_set_update(found, hits);
	}

	for (i = 0; tables && i < tables->len; i++) {
		struct sp_set *hits = static_cast<struct sp_set*>(sp_map_get(
			self->by_identity, sp_fmt("Table %s", sp_match_group(static_cast<const struct sp_match*>(tables->items[i]), 1))));

		if (hits)
			sp_set_update(found, hits);
	}

	return found;
}

/**
 * @brief Orders edges by relation priority, then by target.
 *
 * @param a    First edge.
 * @param b    Second edge.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_neighbour(const void *a, const void *b, void *ctx)
{
	const struct relation_graph_neighbour *x = static_cast<const struct relation_graph_neighbour*>(a), *y = static_cast<const struct relation_graph_neighbour*>(b);
	int64_t px = priority_of(x->relation), py = priority_of(y->relation);

	if (px != py)
		return px < py ? -1 : 1;

	return strcmp(x->target, y->target);
}

/**
 * @brief Adds an edge unless the same one is already there.
 *
 * @param found     Vector of struct relation_graph_neighbour *.
 * @param seen      Keys of the edges already added.
 * @param relation  Relation name.
 * @param target    Related unit.
 */

static void add_edge(struct sp_vec *found, struct sp_set *seen, const char *relation,
		     const char *target)
{
	struct relation_graph_neighbour *edge;

	if (!sp_set_add(seen, sp_fmt("%s\n%s", relation, target)))
		return;

	edge = SP_NEW(struct relation_graph_neighbour);
	edge->relation = relation;
	edge->target = target;
	sp_vec_push(found, edge);
}

/**
 * @brief Gives everything a unit is related to, and how.
 *
 * Sorted by relation priority, then by target, so the recorded reason a
 * companion was reached is the same from run to run.
 *
 * @param self       Graph.
 * @param source_id  Unit to start from.
 * @return Vector of struct relation_graph_neighbour *, without duplicates;
 *         empty when the unit is unknown.
 */

struct sp_vec *relation_graph_neighbours(const struct relation_graph *self,
					 const char *source_id)
{
	sp_val *unit = spv_get(self->units, source_id);
	struct sp_vec *found = sp_vec_new();
	struct sp_set *seen = sp_set_new();
	struct sp_strv *targets, *tokens, *row;
	const char *relation;
	size_t i, j;

	if (!unit)
		return found;

	targets = sp_set_items(cited(self, unit));

	for (i = 0; i < targets->len; i++) {
		if (!sp_streq(targets->items[i], source_id))
			add_edge(found, seen, STANDARD_EVIDENCE_COMPLETION_EXPLICIT_REFERENCE,
				 targets->items[i]);
	}

	relation = sp_set_has(self->is_row, source_id)
			   ? STANDARD_EVIDENCE_COMPLETION_TABLE_IDENTIFIER
			   : STANDARD_EVIDENCE_COMPLETION_SHARED_IDENTIFIER;
	tokens = identifiers(spv_str_or(spv_get(unit, "text"), ""));

	for (i = 0; i < tokens->len; i++) {
		struct sp_set *sources = static_cast<struct sp_set*>(sp_map_get(self->by_identifier, normalise(tokens->items[i])));
		struct sp_strv *members = sources ? sp_set_items(sources) : sp_strv_new();

		for (j = 0; j < members->len; j++) {
			if (!sp_streq(members->items[j], source_id))
				add_edge(found, seen, relation, members->items[j]);
		}
	}

	row = static_cast<struct sp_strv*>(sp_map_get(self->siblings, spv_str_or(spv_get(unit, "section"), "")));

	if (row && sp_strv_contains(row, source_id)) {
		int64_t index = (int64_t)sp_strv_index(row, source_id);
		int64_t steps[2] = { index - 1, index + 1 };

		for (i = 0; i < 2; i++) {
			if (0 <= steps[i] && steps[i] < (int64_t)row->len)
				add_edge(found, seen, STANDARD_EVIDENCE_COMPLETION_DECLARATION_SIBLING,
					 row->items[steps[i]]);
		}
	}

	sp_vec_sort(found, cmp_neighbour, NULL);

	return found;
}

/**
 * @brief Prepares completion over a corpus.
 *
 * The graph covers every unit; only the units not marked as non-retrievable
 * are scored.
 *
 * @param units  List of unit dicts.
 * @return The completion; NULL with a pending error on failure.
 * @exception KeyError when a unit has no "source_id".
 */

struct completion *completion_new(const sp_val *units)
{
	struct completion *self = SP_NEW(struct completion);
	struct sp_strv *texts = sp_strv_new();
	sp_val *unit;

	self->graph = relation_graph_new(units);

	if (!self->graph)
		return NULL;

	self->order = sp_strv_new();
	self->position = sp_map_new();

	SPV_LIST_FOREACH(units, unit) {
		sp_val *retrievable = spv_get(unit, "retrievable");

		if (spv_has(unit, "retrievable") && !spv_truthy(retrievable))
			continue;

		sp_map_set(self->position, spv_get_str(unit, "source_id"),
			   spv_int((int64_t)self->order->len));
		sp_strv_push(self->order, spv_get_str(unit, "source_id"));
		sp_strv_push(texts, searchable(unit));
	}

	self->scorer = bm25_new(texts);

	return self;
}

/**
 * @brief Scores one unit against the terms of a query.
 *
 * @param self       Completion.
 * @param terms      Tokens of the query.
 * @param source_id  Unit to score.
 * @return The BM25 score; 0.0 for a unit that is not scored.
 */

double completion_score(const struct completion *self, const struct sp_strv *terms,
			const char *source_id)
{
	sp_val *index = static_cast<sp_val*>(sp_map_get(self->position, source_id));

	return index ? bm25_score(self->scorer, terms, spv_as_int(index, 0)) : 0.0;
}

/**
 * @brief Orders companions by priority, then by falling score, then by source id.
 *
 * @param a    First companion dict.
 * @param b    Second companion dict.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_candidate(const void *a, const void *b, void *ctx)
{
	const sp_val *x = static_cast<const sp_val*>(a), *y = static_cast<const sp_val*>(b);
	int64_t px = spv_get_int(x, "priority", 0), py = spv_get_int(y, "priority", 0);
	double sx = spv_get_float(x, "score", 0), sy = spv_get_float(y, "score", 0);

	if (px != py)
		return px < py ? -1 : 1;

	if (sx != sy)
		return sx > sy ? -1 : 1;

	return strcmp(spv_get_str(x, "source_id"), spv_get_str(y, "source_id"));
}

/**
 * @brief Gives every companion the graph offers, with why it was reached.
 *
 * One target reached by several relations, or from several primaries, keeps
 * the strongest relation and, on a tie, the lowest primary source id.
 *
 * @param self     Completion.
 * @param query    The question, for ranking companions of equal relation.
 * @param primary  Source ids of the primary hits; none of them is offered.
 * @return A list of dicts with "source_id", "relation", "priority",
 *         "reached_from" and "score", sorted by priority, then by falling
 *         score, then by source id.
 */

sp_val *completion_candidates(const struct completion *self, const char *query,
			      const struct sp_strv *primary)
{
	struct sp_strv *terms = standard_retrieval_tokenize(query);
	struct sp_strv *sources = sp_strv_sorted(primary);
	struct sp_map *best = sp_map_new();
	struct sp_vec *values;
	sp_val *out;
	size_t i, j;

	for (i = 0; i < sources->len; i++) {
		const char *source = sources->items[i];
		struct sp_vec *edges = relation_graph_neighbours(self->graph, source);

		for (j = 0; j < edges->len; j++) {
			const struct relation_graph_neighbour *edge = static_cast<const struct relation_graph_neighbour*>(edges->items[j]);
			int64_t rank;
			sp_val *seen;

			if (sp_strv_contains(primary, edge->target))
				continue;

			rank = priority_of(edge->relation);
			seen = static_cast<sp_val*>(sp_map_get(best, edge->target));

			/*
			 * A companion reachable from several primaries keeps the
			 * strongest relation, and on a tie the lowest source id,
			 * never whichever the walk happened to reach first.
			 */

			if (!seen || rank < spv_get_int(seen, "priority", 0) ||
			    (rank == spv_get_int(seen, "priority", 0) &&
			     strcmp(source, spv_get_str(seen, "reached_from")) < 0)) {
				double score = completion_score(self, terms, edge->target);

				if (sp_err())
					return NULL;

				sp_map_set(best, edge->target,
					   spv_dict_of("source_id", spv_str(edge->target),
						       "relation", spv_str(edge->relation),
						       "priority", spv_int(rank),
						       "reached_from", spv_str(source),
						       "score", spv_float(score), NULL));
			}
		}
	}

	values = sp_map_values(best);
	sp_vec_sort(values, cmp_candidate, NULL);
	out = spv_list();

	for (i = 0; i < values->len; i++)
		spv_append(out, static_cast<sp_val*>(values->items[i]));

	return out;
}

/**
 * @brief Gives the primary hits, in their own order, then the chosen companions.
 *
 * @param self     Completion.
 * @param query    The question.
 * @param primary  Source ids of the primary hits.
 * @param budget   Most companions to append; 3 by default.
 * @return A list of dicts: {"source_id", "role": "PRIMARY", "relation": None}
 *         for each primary, then {"source_id", "role": "COMPANION",
 *         "relation", "reached_from"} for each companion.
 */

sp_val *completion_complete(const struct completion *self, const char *query,
			    const struct sp_strv *primary, int64_t budget)
{
	sp_val *candidates = completion_candidates(self, query, primary);
	sp_val *out, *item;
	size_t i;

	if (!candidates)
		return NULL;

	out = spv_list();

	for (i = 0; i < primary->len; i++)
		spv_append(out, spv_dict_of("source_id", spv_str(primary->items[i]),
					    "role", spv_str("PRIMARY"), "relation", NULL, NULL));

	SPV_LIST_FOREACH(spv_slice(candidates, 0, budget), item)
		spv_append(out, spv_dict_of("source_id", spv_get(item, "source_id"),
					    "role", spv_str("COMPANION"),
					    "relation", spv_get(item, "relation"),
					    "reached_from", spv_get(item, "reached_from"), NULL));

	return out;
}
