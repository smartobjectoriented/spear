/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Deterministic, label-based retrieval evaluation; no model judging.
 *
 * Each labelled query is searched in every mode and scored by the rank of the
 * first result that is one of its expected sources or lies in its expected
 * section.
 */

#ifndef STANDARD_STANDARD_RETRIEVAL_EVAL_H
#define STANDARD_STANDARD_RETRIEVAL_EVAL_H

#include <common/sp.h>

class StandardRetrieval;
class StandardRetrievalEvaluationItem;
class StandardRetrievalEvaluationReport;
class StandardRetrievalMetrics;

/** @brief One labelled query. */

class StandardRetrievalEvaluationItem {
public:
	const char *query;
	const char *standard_id;
	const char *revision;
	const char *category;
	Strv *expected_source_ids;
	const char *expected_section;        /**< NULL when no section is expected. */

	/**
	 * @brief Creates an empty labelled query.
	 *
	 * @return A zeroed item with no expected source and no expected section.
	 */

	static StandardRetrievalEvaluationItem *create();
};

/** @brief What one mode scored over a set of labelled queries. */

class StandardRetrievalMetrics {
public:
	int64_t query_count;
	double recall_at_1;
	double recall_at_3;
	double recall_at_5;
	double mrr;
	double exact_section_hit_rate;
	double median_latency_ms;
	double p95_latency_ms;

	/**
	 * @brief Serializes metrics.
	 *
	 * @return A dict with one key per field, in declaration order.
	 */

	sp_val *to_val() const;
};

/** @brief The metrics of every mode, overall and by category. */

class StandardRetrievalEvaluationReport {
public:
	Map *modes;          /**< Mode to StandardRetrievalMetrics *. */

	/** Category to a Map * of mode to StandardRetrievalMetrics *. */

	Map *by_category;
	const char *embedding_model;   /**< NULL when the retrieval has no embedder. */
	sp_val *retrieval_policy;      /**< Dict of the policy's fields. */

	/**
	 * @brief Serializes a report.
	 *
	 * @return A dict with "modes", "by_category", "embedding_model" and
	 *         "retrieval_policy".
	 */

	sp_val *to_val() const;

	/**
	 * @brief Writes a report as JSON.
	 *
	 * @return The serialized report with sorted keys, indented by two spaces.
	 */

	char *to_json() const;

	/**
	 * @brief Writes the overall metrics, one mode per line.
	 *
	 * @return Lines of the form "<mode>: R@1=... R@3=... R@5=... MRR=...
	 *         exact-section=...", to three decimals, joined by "\n".
	 */

	char *to_text() const;
};

/**
 * @brief Scores a retrieval against labelled queries.
 *
 * Every query is searched with a limit of 5 and cross references expanded. A
 * query that expects nothing is a hit at rank 1 exactly when nothing is
 * returned.
 *
 * @param retrieval  Retrieval to score.
 * @param items      Vector of StandardRetrievalEvaluationItem *.
 * @param modes      Modes to run; NULL for "lexical", "vector" and "hybrid".
 * @return The report; NULL with a pending error on failure.
 * @exception ValueError when @p items is empty, or a search refuses a query.
 * @exception StandardStoreError when the store cannot serve a search.
 */

StandardRetrievalEvaluationReport *
standard_retrieval_eval_evaluate_retrieval(StandardRetrieval *retrieval,
					   const Vec *items,
					   const Strv *modes);

#endif
