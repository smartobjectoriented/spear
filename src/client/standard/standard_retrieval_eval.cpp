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
#include <common/sp_time.h>
#include <client/standard/standard_retrieval.h>
#include <client/standard/standard_vector_index.h>

/**
 * @brief Creates an empty labelled query.
 *
 * @return A zeroed item with no expected source and no expected section.
 */

StandardRetrievalEvaluationItem *StandardRetrievalEvaluationItem::create()
{
	StandardRetrievalEvaluationItem *self =
		SP_NEW(StandardRetrievalEvaluationItem);

	self->expected_source_ids = Strv::create();
	self->expected_section = NULL;

	return self;
}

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

/**
 * @brief Writes the overall metrics, one mode per line.
 *
 * @return Lines of the form "<mode>: R@1=... R@3=... R@5=... MRR=...
 *         exact-section=...", to three decimals, joined by "\n".
 */

char *StandardRetrievalEvaluationReport::to_text() const
{
	Strv *lines = Strv::create();
	const char *mode;
	void *value;

	SP_MAP_FOREACH(this->modes, mode, value) {
		const StandardRetrievalMetrics *metrics = static_cast<const StandardRetrievalMetrics*>(value);

		lines->push(sp_fmt("%s: R@1=%.3f R@3=%.3f R@5=%.3f MRR=%.3f "
					   "exact-section=%.3f",
					   mode, metrics->recall_at_1, metrics->recall_at_3,
					   metrics->recall_at_5, metrics->mrr,
					   metrics->exact_section_hit_rate));
	}

	return sp_join("\n", lines);
}

/** @brief The rank one labelled query reached, and how long it took. */

struct observation {
	const StandardRetrievalEvaluationItem *item;
	int64_t rank;   /**< 0 when nothing relevant was returned. */
	double elapsed; /**< Milliseconds. */
};

/**
 * @brief Orders two doubles, for sorting latencies.
 *
 * @param a    First value, a double *.
 * @param b    Second value, a double *.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_double(const void *a, const void *b, void *ctx)
{
	double x = *(const double *)a, y = *(const double *)b;

	return x < y ? -1 : x > y ? 1 : 0;
}

/**
 * @brief Rounds a number to a count of decimals, halves to even on its exact value.
 *
 * @param value     Number to round.
 * @param decimals  Decimals to keep.
 * @return The nearest double to the rounded decimal.
 */

static double round_to(double value, int decimals)
{
	if (!isfinite(value))
		return value;

	return strtod(sp_fmt("%.*f", decimals, value), NULL);
}

/**
 * @brief Adds a term to a compensated running sum.
 *
 * The compensation keeps the low-order bits each addition loses, so the
 * total does not depend on the order small and large terms arrive in.
 *
 * @param sum   Running sum.
 * @param comp  Running compensation.
 * @param x     Term to add.
 */

static void neumaier_add(double *sum, double *comp, double x)
{
	double t = *sum + x;

	if (fabs(*sum) >= fabs(x))
		*comp += (*sum - t) + x;
	else
		*comp += (x - t) + *sum;

	*sum = t;
}

/**
 * @brief Tells whether a result is one a labelled query expects.
 *
 * @param item    The labelled query.
 * @param result  One result of its search.
 * @return true when the result is an expected source or lies in the expected section.
 */

static bool relevant(const StandardRetrievalEvaluationItem *item,
		     const StandardSearchResult *result)
{
	if (item->expected_source_ids->contains(result->source_id))
		return true;

	return item->expected_section && result->section &&
	       sp_streq(result->section, item->expected_section);
}

/**
 * @brief Searches every labelled query in one mode and scores the results.
 *
 * @param retrieval  Retrieval to score.
 * @param items      Vector of StandardRetrievalEvaluationItem *, not empty.
 * @param mode       Mode to search in.
 * @return The metrics; NULL with a pending error when a search fails.
 */

static StandardRetrievalMetrics *evaluate_mode(StandardRetrieval *retrieval,
							const Vec *items,
							const char *mode)
{
	struct standard_retrieval_search_opts opts = { 0 };
	StandardRetrievalMetrics *metrics = SP_NEW(StandardRetrievalMetrics);
	struct observation *observations;
	Vec *latencies = Vec::create();
	int64_t count, hits1 = 0, hits3 = 0, hits5 = 0, structural = 0, structural_hits = 0;
	double mrr = 0.0, comp = 0.0, median;
	size_t i, j, n, p95_index;

	opts.mode = mode;
	opts.limit = spv_int(5);
	opts.expand_cross_references = spv_bool(true);
	observations = SP_NEW_N(struct observation, items->len ? items->len : 1);

	for (i = 0; i < items->len; i++) {
		const StandardRetrievalEvaluationItem *item = static_cast<const StandardRetrievalEvaluationItem*>(items->items[i]);
		double started = sp_time_perf_counter(), elapsed;
		Vec *results;
		int64_t rank = 0;

		results = retrieval->search(item->standard_id, item->revision,
						    item->query, &opts);

		if (!results)
			return NULL;

		elapsed = (sp_time_perf_counter() - started) * 1000;

		if (!item->expected_source_ids->len && !item->expected_section) {
			rank = !results->len ? 1 : 0;
		} else {
			for (j = 0; j < results->len; j++) {
				const StandardSearchResult *result = static_cast<const StandardSearchResult*>(results->items[j]);

				if (relevant(item, result) && (!rank || result->rank < rank))
					rank = result->rank;
			}
		}

		observations[i].item = item;
		observations[i].rank = rank;
		observations[i].elapsed = elapsed;
	}

	count = (int64_t)items->len;

	for (i = 0; i < items->len; i++) {
		const struct observation *o = &observations[i];
		double *latency = SP_NEW(double);

		hits1 += o->rank && o->rank <= 1;
		hits3 += o->rank && o->rank <= 3;
		hits5 += o->rank && o->rank <= 5;

		if (o->rank)
			neumaier_add(&mrr, &comp, 1.0 / (double)o->rank);

		if (sp_streq(o->item->category, "structural")) {
			structural++;
			structural_hits += o->rank == 1;
		}

		*latency = o->elapsed;
		latencies->push(latency);
	}

	if (comp && isfinite(comp))
		mrr += comp;

	latencies->sort(cmp_double, NULL);
	n = latencies->len;
	p95_index = (size_t)(.95 * (double)n);

	if (p95_index > n - 1)
		p95_index = n - 1;

	if (n % 2)
		median = *(double *)latencies->items[n / 2];
	else
		median = (*(double *)latencies->items[n / 2 - 1] +
			  *(double *)latencies->items[n / 2]) / 2;

	metrics->query_count = count;
	metrics->recall_at_1 = (double)hits1 / (double)count;
	metrics->recall_at_3 = (double)hits3 / (double)count;
	metrics->recall_at_5 = (double)hits5 / (double)count;
	metrics->mrr = mrr / (double)count;
	metrics->exact_section_hit_rate =
		structural ? (double)structural_hits / (double)structural : 0.0;
	metrics->median_latency_ms = round_to(median, 6);
	metrics->p95_latency_ms = round_to(*(double *)latencies->items[p95_index], 6);

	return metrics;
}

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
					   const Strv *modes)
{
	StandardRetrievalEvaluationReport *report;
	Set *names;
	Strv *categories;
	size_t i, j, m;

	if (!items || !items->len)
		return static_cast<StandardRetrievalEvaluationReport*>(sp_raise(&ValueError, "retrieval evaluation requires labeled items"));

	if (!modes)
		modes = Strv::of("lexical", "vector", "hybrid", NULL);

	report = SP_NEW(StandardRetrievalEvaluationReport);
	report->modes = Map::create();
	report->by_category = Map::create();

	for (m = 0; m < modes->len; m++) {
		StandardRetrievalMetrics *metrics =
			evaluate_mode(retrieval, items, modes->items[m]);

		if (!metrics)
			return NULL;

		report->modes->set(modes->items[m], metrics);
	}

	names = Set::create();

	for (i = 0; i < items->len; i++)
		Set::add(names, ((const StandardRetrievalEvaluationItem *)
					   items->items[i])->category);

	categories = names->sorted();

	for (i = 0; i < categories->len; i++) {
		Vec *selected = Vec::create();
		Map *by_mode = Map::create();

		for (j = 0; j < items->len; j++) {
			const StandardRetrievalEvaluationItem *item = static_cast<const StandardRetrievalEvaluationItem*>(items->items[j]);

			if (sp_streq(item->category, categories->items[i]))
				selected->push((void *)item);
		}

		for (m = 0; m < modes->len; m++) {
			StandardRetrievalMetrics *metrics =
				evaluate_mode(retrieval, selected, modes->items[m]);

			if (!metrics)
				return NULL;

			by_mode->set(modes->items[m], metrics);
		}

		report->by_category->set(categories->items[i], by_mode);
	}

	report->embedding_model = retrieval->embedder ? retrieval->embedder->model_id : NULL;
	report->retrieval_policy = retrieval->policy->to_val();

	return report;
}
