/* SPDX-License-Identifier: Apache-2.0 */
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

const struct sp_strv *standard_evidence_completion_priority(void);

/** @brief BM25 over a set of documents, with the atomic index's constants. */

struct bm25 {
	sp_val *terms;       /**< List, one dict of term to count per document. */
	sp_val *frequency;   /**< Dict of term to the number of documents holding it. */
	sp_val *lengths;     /**< List of int: the number of tokens of each document. */
	double average;      /**< Mean document length; 0.0 without documents. */
};

/**
 * @brief Indexes a set of documents.
 *
 * @param documents  Text of each document; NULL reads as empty.
 * @return The scorer.
 */

struct bm25 *bm25_new(const struct sp_strv *documents);

/**
 * @brief Scores one document against the terms of a query.
 *
 * @param self         Scorer.
 * @param query_terms  Tokens of the query.
 * @param index        Position of the document among those indexed.
 * @return The BM25 score; 0.0 when no term occurs in the document.
 * @exception IndexError when @p index names no document; test sp_err().
 */

double bm25_score(const struct bm25 *self, const struct sp_strv *query_terms, int64_t index);

/** @brief One edge of the relation graph, as seen from a unit. */

struct relation_graph_neighbour {
	const char *relation;   /**< One of the relation names. */
	const char *target;     /**< Source identifier of the related unit. */
};

/** @brief What the document says relates to what. Built from units alone. */

struct relation_graph {
	sp_val *units;                  /**< Dict of source id to unit dict. */
	struct sp_map *records;         /**< Source id to a vector of struct provision_record *. */
	struct sp_map *by_identity;     /**< Printed identity to a struct sp_set * of source ids. */
	struct sp_map *by_identifier;   /**< Normalized name to a struct sp_set * of source ids. */
	struct sp_set *is_row;          /**< Source ids of the units that are table rows. */

	/**
	 * Section to a struct sp_strv * of the declarations directly under it,
	 * in document order.
	 */

	struct sp_map *siblings;
};

/**
 * @brief Builds the graph of a corpus.
 *
 * @param units  List of unit dicts, each with a "source_id".
 * @return The graph; NULL with a pending error on failure.
 * @exception KeyError when a unit has no "source_id".
 */

struct relation_graph *relation_graph_new(const sp_val *units);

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
					 const char *source_id);

/** @brief Primary atomic evidence, plus companions reached through the graph. */

struct completion {
	struct relation_graph *graph;
	struct sp_strv *order;      /**< Source ids of the retrievable units, in corpus order. */
	struct sp_map *position;    /**< Source id to its index in `order`, an int value. */
	struct bm25 *scorer;        /**< Over the retrievable units, in `order`. */
};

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

struct completion *completion_new(const sp_val *units);

/**
 * @brief Scores one unit against the terms of a query.
 *
 * @param self       Completion.
 * @param terms      Tokens of the query.
 * @param source_id  Unit to score.
 * @return The BM25 score; 0.0 for a unit that is not scored.
 */

double completion_score(const struct completion *self, const struct sp_strv *terms,
			const char *source_id);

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
			      const struct sp_strv *primary);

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
			    const struct sp_strv *primary, int64_t budget);

#endif
