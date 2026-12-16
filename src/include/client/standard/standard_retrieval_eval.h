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
class StandardRetrievalEvaluationReport;
class StandardRetrievalMetrics;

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
};

#endif
