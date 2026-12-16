/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
	Strv *tokens = StandardRetrieval::tokenize(text);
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

Bm25 *Bm25::create(const Strv *documents)
{
	Bm25 *self = SP_NEW(Bm25);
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
 * @param query_terms  Tokens of the query.
 * @param index        Position of the document among those indexed.
 * @return The BM25 score; 0.0 when no term occurs in the document.
 * @exception IndexError when @p index names no document; test sp_err().
 */

double Bm25::score(const Strv *query_terms, int64_t index) const
{
	int64_t documents = (int64_t)spv_len(this->terms);
	double total = 0.0, length, average;
	sp_val *terms;
	size_t i;

	if (index < 0)
		index += documents;

	if (index < 0 || index >= documents) {
		sp_raise(&IndexError, "list index out of range");
		return 0.0;
	}

	length = (double)spv_as_int(spv_at(this->lengths, index), 0);
	terms = spv_at(this->terms, index);
	average = this->average ? this->average : 1;

	for (i = 0; i < query_terms->len; i++) {
		int64_t count = spv_get_int(terms, query_terms->items[i], 0);
		int64_t n;
		double idf;

		if (!count)
			continue;

		n = spv_get_int(this->frequency, query_terms->items[i], 0);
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
	Strv *parts = Strv::create();
	sp_val *structure = spv_get(unit, "table_structure"), *column;
	const char *caption;

	if (spv_is_dict(structure)) {
		caption = spv_str_or(spv_get(structure, "caption"), "");

		if (*caption)
			parts->push(caption);

		SPV_LIST_FOREACH(spv_get(structure, "columns"), column) {
			if (spv_truthy(column))
				parts->push(spv_as_str(column));
		}
	}

	parts->push(spv_str_or(spv_get(unit, "text"), ""));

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

const Strv *standard_evidence_completion_priority(void)
{
	static Strv *priority;

	if (!priority)
		priority = Strv::of(STANDARD_EVIDENCE_COMPLETION_EXPLICIT_REFERENCE,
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
	return (int64_t)Strv::index(standard_evidence_completion_priority(), relation);
}

/**
 * @brief Gives the pattern of a printed reference to a table.
 *
 * @return The compiled pattern.
 */

static Re *table_reference(void)
{
	return Re::compile("\\bTable\\s+(\\d+(?:[.\\-]\\d+)*)", SP_RE_I);
}

/**
 * @brief Gives the field-shaped names of a text, by the extractor the guards use.
 *
 * @param text  Text to scan; NULL reads as "".
 * @return The names as written, without duplicates, in order of occurrence.
 */

static Strv *identifiers(const char *text)
{
	Strv *found = normative_claims_identifier_findall(sp_or(text, ""));
	Set *seen = Set::create();
	Strv *out = Strv::create();
	size_t i;

	for (i = 0; found && i < found->len; i++) {
		const char *token = found->items[i];

		if (Set::has(normative_claims_not_identifiers(), sp_upper(token)))
			continue;

		if (Set::add(seen, token))
			out->push(token);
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
	return sp_lower(Re::sub_p("[-_\\s]", 0, "", token, 0));
}

/**
 * @brief Adds a source id to the set a map holds under a key.
 *
 * @param map     Key to Set *.
 * @param key     Key.
 * @param source  Source id to add.
 */

static void map_set_add(Map *map, const char *key, const char *source)
{
	Set *set = static_cast<Set*>(map->get(key));

	if (!set) {
		set = Set::create();
		map->set(key, set);
	}

	Set::add(set, source);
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

RelationGraph *RelationGraph::create(const sp_val *units)
{
	RelationGraph *self = SP_NEW(RelationGraph);
	Vec *records, *declarations = Vec::create();
	const char *source;
	sp_val *unit;
	size_t i, j;

	self->units = spv_dict();
	self->records = Map::create();
	self->by_identity = Map::create();
	self->by_identifier = Map::create();
	self->is_row = Set::create();
	self->siblings = Map::create();

	SPV_LIST_FOREACH(units, unit) {
		if (!spv_has(unit, "source_id"))
			return static_cast<RelationGraph*>(sp_raise(&KeyError, "'source_id'"));

		spv_set(self->units, spv_get_str(unit, "source_id"), unit);
	}

	records = provision_identity_records_for_units(units, NULL);

	if (!records)
		return NULL;

	for (i = 0; i < records->len; i++) {
		ProvisionRecord *record = static_cast<ProvisionRecord*>(records->items[i]);
		const ProvisionIdentityKey *key = record->key;
		Vec *list = static_cast<Vec*>(self->records->get(record->source_id));

		if (!list) {
			list = Vec::create();
			self->records->set(record->source_id, list);
		}

		list->push(record);

		if (key->type == PROVISION_IDENTITY_KEY_PROVISION && ProvisionKey::of(key)->ordinal) {
			map_set_add(self->by_identity, ProvisionIdentityKey::str(key),
				    record->source_id);

			if (sp_streq(record->declaration_status, PROVISION_IDENTITY_DECLARATION)) {
				struct declaration *item = SP_NEW(struct declaration);

				item->section = key->section;
				item->source = record->source_id;
				declarations->push(item);
			}
		} else if (key->type == PROVISION_IDENTITY_KEY_TABLE_ROW) {
			const TableRowKey *row = TableRowKey::of(key);

			map_set_add(self->by_identity,
				    sp_fmt("TableRow %s:%lld", row->table, (long long)row->row),
				    record->source_id);
			map_set_add(self->by_identity, sp_fmt("Table %s", row->table),
				    record->source_id);
			Set::add(self->is_row, record->source_id);
		}
	}

	SPV_DICT_FOREACH(self->units, source, unit) {
		Strv *tokens = identifiers(spv_str_or(spv_get(unit, "text"), ""));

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

	declarations->sort(cmp_declaration, NULL);

	for (i = 0; i < declarations->len; i++) {
		const struct declaration *item = static_cast<const struct declaration*>(declarations->items[i]);
		Strv *row = static_cast<Strv*>(self->siblings->get(item->section));

		if (!row) {
			row = Strv::create();
			self->siblings->set(item->section, row);
		}

		row->push(item->source);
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

static Set *cited(const RelationGraph *self, const sp_val *unit)
{
	const char *text = spv_str_or(spv_get(unit, "text"), "");
	Set *found = Set::create();
	Vec *labels = provision_identity_labels_in(text);
	Vec *tables = Re::finditer(table_reference(), text);
	size_t i;

	for (i = 0; labels && i < labels->len; i++) {
		const struct provision_identity_label *label = static_cast<const struct provision_identity_label*>(labels->items[i]);
		char *printed = sp_slice(text, (int64_t)label->start, (int64_t)label->end);
		Set *hits;

		/* The ordinal as printed: a leading zero names no declared key. */

		hits = static_cast<Set*>(self->by_identity->get(
				  sp_fmt("%s %s-%s", label->kind, label->section,
					 printed + sp_rfind(printed, "-") + 1)));

		if (hits)
			found->update(hits);
	}

	for (i = 0; tables && i < tables->len; i++) {
		Set *hits = static_cast<Set*>(self->by_identity->get(sp_fmt("Table %s", Match::group(static_cast<const Match*>(tables->items[i]), 1))));

		if (hits)
			found->update(hits);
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

static void add_edge(Vec *found, Set *seen, const char *relation,
		     const char *target)
{
	struct relation_graph_neighbour *edge;

	if (!Set::add(seen, sp_fmt("%s\n%s", relation, target)))
		return;

	edge = SP_NEW(struct relation_graph_neighbour);
	edge->relation = relation;
	edge->target = target;
	found->push(edge);
}

/**
 * @brief Gives everything a unit is related to, and how.
 *
 * Sorted by relation priority, then by target, so the recorded reason a
 * companion was reached is the same from run to run.
 *
 * @param source_id  Unit to start from.
 * @return Vector of struct relation_graph_neighbour *, without duplicates;
 *         empty when the unit is unknown.
 */

Vec *RelationGraph::neighbours(const char *source_id) const
{
	sp_val *unit = spv_get(this->units, source_id);
	Vec *found = Vec::create();
	Set *seen = Set::create();
	Strv *targets, *tokens, *row;
	const char *relation;
	size_t i, j;

	if (!unit)
		return found;

	targets = Set::items(cited(this, unit));

	for (i = 0; i < targets->len; i++) {
		if (!sp_streq(targets->items[i], source_id))
			add_edge(found, seen, STANDARD_EVIDENCE_COMPLETION_EXPLICIT_REFERENCE,
				 targets->items[i]);
	}

	relation = Set::has(this->is_row, source_id)
			   ? STANDARD_EVIDENCE_COMPLETION_TABLE_IDENTIFIER
			   : STANDARD_EVIDENCE_COMPLETION_SHARED_IDENTIFIER;
	tokens = identifiers(spv_str_or(spv_get(unit, "text"), ""));

	for (i = 0; i < tokens->len; i++) {
		Set *sources = static_cast<Set*>(this->by_identifier->get(normalise(tokens->items[i])));
		Strv *members = sources ? Set::items(sources) : Strv::create();

		for (j = 0; j < members->len; j++) {
			if (!sp_streq(members->items[j], source_id))
				add_edge(found, seen, relation, members->items[j]);
		}
	}

	row = static_cast<Strv*>(this->siblings->get(spv_str_or(spv_get(unit, "section"), "")));

	if (row && row->contains(source_id)) {
		int64_t index = (int64_t)Strv::index(row, source_id);
		int64_t steps[2] = { index - 1, index + 1 };

		for (i = 0; i < 2; i++) {
			if (0 <= steps[i] && steps[i] < (int64_t)row->len)
				add_edge(found, seen, STANDARD_EVIDENCE_COMPLETION_DECLARATION_SIBLING,
					 row->items[steps[i]]);
		}
	}

	found->sort(cmp_neighbour, NULL);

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

Completion *Completion::create(const sp_val *units)
{
	Completion *self = SP_NEW(Completion);
	Strv *texts = Strv::create();
	sp_val *unit;

	self->graph = RelationGraph::create(units);

	if (!self->graph)
		return NULL;

	self->order = Strv::create();
	self->position = Map::create();

	SPV_LIST_FOREACH(units, unit) {
		sp_val *retrievable = spv_get(unit, "retrievable");

		if (spv_has(unit, "retrievable") && !spv_truthy(retrievable))
			continue;

		self->position->set(spv_get_str(unit, "source_id"),
			   spv_int((int64_t)self->order->len));
		self->order->push(spv_get_str(unit, "source_id"));
		texts->push(searchable(unit));
	}

	self->scorer = Bm25::create(texts);

	return self;
}

/**
 * @brief Scores one unit against the terms of a query.
 *
 * @param terms      Tokens of the query.
 * @param source_id  Unit to score.
 * @return The BM25 score; 0.0 for a unit that is not scored.
 */

double Completion::score(const Strv *terms, const char *source_id) const
{
	sp_val *index = static_cast<sp_val*>(this->position->get(source_id));

	return index ? this->scorer->score(terms, spv_as_int(index, 0)) : 0.0;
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
 * @param query    The question, for ranking companions of equal relation.
 * @param primary  Source ids of the primary hits; none of them is offered.
 * @return A list of dicts with "source_id", "relation", "priority",
 *         "reached_from" and "score", sorted by priority, then by falling
 *         score, then by source id.
 */

sp_val *Completion::candidates(const char *query, const Strv *primary) const
{
	Strv *terms = StandardRetrieval::tokenize(query);
	Strv *sources = primary->sorted();
	Map *best = Map::create();
	Vec *values;
	sp_val *out;
	size_t i, j;

	for (i = 0; i < sources->len; i++) {
		const char *source = sources->items[i];
		Vec *edges = this->graph->neighbours(source);

		for (j = 0; j < edges->len; j++) {
			const struct relation_graph_neighbour *edge = static_cast<const struct relation_graph_neighbour*>(edges->items[j]);
			int64_t rank;
			sp_val *seen;

			if (primary->contains(edge->target))
				continue;

			rank = priority_of(edge->relation);
			seen = static_cast<sp_val*>(best->get(edge->target));

			/*
			 * A companion reachable from several primaries keeps the
			 * strongest relation, and on a tie the lowest source id,
			 * never whichever the walk happened to reach first.
			 */

			if (!seen || rank < spv_get_int(seen, "priority", 0) ||
			    (rank == spv_get_int(seen, "priority", 0) &&
			     strcmp(source, spv_get_str(seen, "reached_from")) < 0)) {
				double score = this->score(terms, edge->target);

				if (sp_err())
					return NULL;

				best->set(edge->target,
					   spv_dict_of("source_id", spv_str(edge->target),
						       "relation", spv_str(edge->relation),
						       "priority", spv_int(rank),
						       "reached_from", spv_str(source),
						       "score", spv_float(score), NULL));
			}
		}
	}

	values = Map::values(best);
	values->sort(cmp_candidate, NULL);
	out = spv_list();

	for (i = 0; i < values->len; i++)
		spv_append(out, static_cast<sp_val*>(values->items[i]));

	return out;
}

/**
 * @brief Gives the primary hits, in their own order, then the chosen companions.
 *
 * @param query    The question.
 * @param primary  Source ids of the primary hits.
 * @param budget   Most companions to append; 3 by default.
 * @return A list of dicts: {"source_id", "role": "PRIMARY", "relation": None}
 *         for each primary, then {"source_id", "role": "COMPANION",
 *         "relation", "reached_from"} for each companion.
 */

sp_val *Completion::complete(const char *query, const Strv *primary, int64_t budget) const
{
	sp_val *candidates = this->candidates(query, primary);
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
