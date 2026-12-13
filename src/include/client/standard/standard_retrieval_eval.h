/* SPDX-License-Identifier: Apache-2.0 */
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

struct standard_retrieval;

/** @brief One labelled query. */

struct standard_retrieval_evaluation_item {
	const char *query;
	const char *standard_id;
	const char *revision;
	const char *category;
	struct sp_strv *expected_source_ids;
	const char *expected_section;        /**< NULL when no section is expected. */
};

/**
 * @brief Creates an empty labelled query.
 *
 * @return A zeroed item with no expected source and no expected section.
 */

struct standard_retrieval_evaluation_item *standard_retrieval_evaluation_item_new(void);

/** @brief What one mode scored over a set of labelled queries. */

struct standard_retrieval_metrics {
	int64_t query_count;
	double recall_at_1;
	double recall_at_3;
	double recall_at_5;
	double mrr;
	double exact_section_hit_rate;
	double median_latency_ms;
	double p95_latency_ms;
};

/**
 * @brief Serializes metrics.
 *
 * @param self  Metrics.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_retrieval_metrics_to_val(const struct standard_retrieval_metrics *self);

/** @brief The metrics of every mode, overall and by category. */

struct standard_retrieval_evaluation_report {
	struct sp_map *modes;          /**< Mode to struct standard_retrieval_metrics *. */

	/** Category to a struct sp_map * of mode to struct standard_retrieval_metrics *. */

	struct sp_map *by_category;
	const char *embedding_model;   /**< NULL when the retrieval has no embedder. */
	sp_val *retrieval_policy;      /**< Dict of the policy's fields. */
};

/**
 * @brief Serializes a report.
 *
 * @param self  Report.
 * @return A dict with "modes", "by_category", "embedding_model" and
 *         "retrieval_policy".
 */

sp_val *standard_retrieval_evaluation_report_to_val(
	const struct standard_retrieval_evaluation_report *self);

/**
 * @brief Writes a report as JSON.
 *
 * @param self  Report.
 * @return The serialized report with sorted keys, indented by two spaces.
 */

char *standard_retrieval_evaluation_report_to_json(
	const struct standard_retrieval_evaluation_report *self);

/**
 * @brief Writes the overall metrics, one mode per line.
 *
 * @param self  Report.
 * @return Lines of the form "<mode>: R@1=... R@3=... R@5=... MRR=...
 *         exact-section=...", to three decimals, joined by "\n".
 */

char *standard_retrieval_evaluation_report_to_text(
	const struct standard_retrieval_evaluation_report *self);

/**
 * @brief Scores a retrieval against labelled queries.
 *
 * Every query is searched with a limit of 5 and cross references expanded. A
 * query that expects nothing is a hit at rank 1 exactly when nothing is
 * returned.
 *
 * @param retrieval  Retrieval to score.
 * @param items      Vector of struct standard_retrieval_evaluation_item *.
 * @param modes      Modes to run; NULL for "lexical", "vector" and "hybrid".
 * @return The report; NULL with a pending error on failure.
 * @exception ValueError when @p items is empty, or a search refuses a query.
 * @exception StandardStoreError when the store cannot serve a search.
 */

struct standard_retrieval_evaluation_report *
standard_retrieval_eval_evaluate_retrieval(struct standard_retrieval *retrieval,
					   const struct sp_vec *items,
					   const struct sp_strv *modes);

#endif
