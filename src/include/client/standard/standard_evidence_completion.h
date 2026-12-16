/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Atomic retrieval, then a bounded walk to evidence it is incomplete without.
 *
 * Atomic BM25 finds a precise object well and misses the provision that
 * completes it; ranking by structural container finds what lives together and
 * buries the precise object among its siblings. So the primary search is not
 * touched: its hits keep their order and their places. What this adds is a
 * small number of companions, reached from a primary hit along a relation the
 * document itself states (a citation, an adjacent declaration, a shared field
 * name), each carrying the reason it was reached.
 *
 * A companion is ordinary atomic evidence. An edge says "this may be relevant
 * too"; it never says "this inherits that provision's force".
 *
 * Nothing here can see a benchmark: it reads no file and is handed units and
 * a query.
 */

#ifndef STANDARD_STANDARD_EVIDENCE_COMPLETION_H
#define STANDARD_STANDARD_EVIDENCE_COMPLETION_H

#include <common/sp.h>

class Bm25;
class Completion;
class RelationGraph;

/** @brief BM25 constants, the same the atomic index uses. */

#define STANDARD_EVIDENCE_COMPLETION_K1 1.5
#define STANDARD_EVIDENCE_COMPLETION_B_PARAM 0.75

/** @brief The relations a companion can be reached along. */

#define STANDARD_EVIDENCE_COMPLETION_EXPLICIT_REFERENCE "EXPLICIT_REFERENCE"
#define STANDARD_EVIDENCE_COMPLETION_SHARED_IDENTIFIER "SHARED_EXACT_TECHNICAL_IDENTIFIER"
#define STANDARD_EVIDENCE_COMPLETION_DECLARATION_SIBLING "IMMEDIATE_DECLARATION_SIBLING"
#define STANDARD_EVIDENCE_COMPLETION_TABLE_IDENTIFIER "TABLE_IDENTIFIER_RELATION"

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

const Strv *standard_evidence_completion_priority(void);

/** @brief BM25 over a set of documents, with the atomic index's constants. */

class Bm25 {
public:
	sp_val *terms;       /**< List, one dict of term to count per document. */
	sp_val *frequency;   /**< Dict of term to the number of documents holding it. */
	sp_val *lengths;     /**< List of int: the number of tokens of each document. */
	double average;      /**< Mean document length; 0.0 without documents. */

	/**
	 * @brief Indexes a set of documents.
	 *
	 * @param documents  Text of each document; NULL reads as empty.
	 * @return The scorer.
	 */

	static Bm25 *create(const Strv *documents);

	/**
	 * @brief Scores one document against the terms of a query.
	 *
	 * @param query_terms  Tokens of the query.
	 * @param index        Position of the document among those indexed.
	 * @return The BM25 score; 0.0 when no term occurs in the document.
	 * @exception IndexError when @p index names no document; test sp_err().
	 */

	double score(const Strv *query_terms, int64_t index) const;
};

/** @brief One edge of the relation graph, as seen from a unit. */

struct relation_graph_neighbour {
	const char *relation;   /**< One of the relation names. */
	const char *target;     /**< Source identifier of the related unit. */
};

/** @brief What the document says relates to what. Built from units alone. */

class RelationGraph {
public:
	sp_val *units;                  /**< Dict of source id to unit dict. */
	Map *records;         /**< Source id to a vector of ProvisionRecord *. */
	Map *by_identity;     /**< Printed identity to a Set * of source ids. */
	Map *by_identifier;   /**< Normalized name to a Set * of source ids. */
	Set *is_row;          /**< Source ids of the units that are table rows. */

	/**
	 * Section to a Strv * of the declarations directly under it,
	 * in document order.
	 */

	Map *siblings;

	/**
	 * @brief Builds the graph of a corpus.
	 *
	 * @param units  List of unit dicts, each with a "source_id".
	 * @return The graph; NULL with a pending error on failure.
	 * @exception KeyError when a unit has no "source_id".
	 */

	static RelationGraph *create(const sp_val *units);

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

	Vec *neighbours(const char *source_id) const;
};

/** @brief Primary atomic evidence, plus companions reached through the graph. */

class Completion {
public:
	RelationGraph *graph;
	Strv *order;      /**< Source ids of the retrievable units, in corpus order. */
	Map *position;    /**< Source id to its index in `order`, an int value. */
	Bm25 *scorer;        /**< Over the retrievable units, in `order`. */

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

	static Completion *create(const sp_val *units);

	/**
	 * @brief Scores one unit against the terms of a query.
	 *
	 * @param terms      Tokens of the query.
	 * @param source_id  Unit to score.
	 * @return The BM25 score; 0.0 for a unit that is not scored.
	 */

	double score(const Strv *terms, const char *source_id) const;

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

	sp_val *candidates(const char *query, const Strv *primary) const;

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

	sp_val *complete(const char *query, const Strv *primary, int64_t budget) const;
};

#endif
