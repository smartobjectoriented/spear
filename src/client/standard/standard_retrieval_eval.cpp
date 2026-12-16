/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Deterministic, label-based retrieval evaluation; no model judging. Each
 * labelled query is searched in every mode and scored by the rank of its
 * first relevant result.
 */

#include <client/standard/standard_retrieval_eval.h>

#include <math.h>
#include <stdlib.h>

#include <common/sp.h>
#include <client/standard/standard_vector_index.h>

/**
 * @brief Serializes metrics.
 *
 * @return A dict with one key per field, in declaration order.
 */

sp_val *StandardRetrievalMetrics::to_val() const
{
	return spv_dict_of("query_count", spv_int(this->query_count),
			   "recall_at_1", spv_float(this->recall_at_1),
			   "recall_at_3", spv_float(this->recall_at_3),
			   "recall_at_5", spv_float(this->recall_at_5),
			   "mrr", spv_float(this->mrr),
			   "exact_section_hit_rate", spv_float(this->exact_section_hit_rate),
			   "median_latency_ms", spv_float(this->median_latency_ms),
			   "p95_latency_ms", spv_float(this->p95_latency_ms), NULL);
}

/**
 * @brief Serializes a map of mode to metrics.
 *
 * @param modes  Mode to StandardRetrievalMetrics *.
 * @return A dict of mode to the metrics' dict, in the map's order.
 */

static sp_val *modes_to_val(const Map *modes)
{
	sp_val *out = spv_dict();
	const char *mode;
	void *metrics;

	SP_MAP_FOREACH(modes, mode, metrics)
		spv_set(out, mode, (static_cast<const StandardRetrievalMetrics*>(metrics))->to_val());

	return out;
}

/**
 * @brief Serializes a report.
 *
 * @return A dict with "modes", "by_category", "embedding_model" and
 *         "retrieval_policy".
 */

sp_val *StandardRetrievalEvaluationReport::to_val() const
{
	sp_val *by_category = spv_dict();
	const char *category;
	void *modes;

	SP_MAP_FOREACH(this->by_category, category, modes)
		spv_set(by_category, category, modes_to_val(static_cast<const Map*>(modes)));

	return spv_dict_of("modes", modes_to_val(this->modes), "by_category", by_category,
			   "embedding_model",
			   this->embedding_model ? spv_str(this->embedding_model) : NULL,
			   "retrieval_policy", this->retrieval_policy, NULL);
}

/**
 * @brief Writes a report as JSON.
 *
 * @return The serialized report with sorted keys, indented by two spaces.
 */

char *StandardRetrievalEvaluationReport::to_json() const
{
	return sp_json_dumps_ex(this->to_val(),
				SP_JSON_SORT_KEYS, 2);
}
