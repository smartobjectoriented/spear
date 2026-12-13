/* SPDX-License-Identifier: Apache-2.0 */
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

struct standard_retrieval_evaluation_item *standard_retrieval_evaluation_item_new(void)
{
	struct standard_retrieval_evaluation_item *self =
		SP_NEW(struct standard_retrieval_evaluation_item);

	self->expected_source_ids = sp_strv_new();
	self->expected_section = NULL;

	return self;
}

/**
 * @brief Serializes metrics.
 *
 * @param self  Metrics.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_retrieval_metrics_to_val(const struct standard_retrieval_metrics *self)
{
	return spv_dict_of("query_count", spv_int(self->query_count),
			   "recall_at_1", spv_float(self->recall_at_1),
			   "recall_at_3", spv_float(self->recall_at_3),
			   "recall_at_5", spv_float(self->recall_at_5),
			   "mrr", spv_float(self->mrr),
			   "exact_section_hit_rate", spv_float(self->exact_section_hit_rate),
			   "median_latency_ms", spv_float(self->median_latency_ms),
			   "p95_latency_ms", spv_float(self->p95_latency_ms), NULL);
}

/**
 * @brief Serializes a map of mode to metrics.
 *
 * @param modes  Mode to struct standard_retrieval_metrics *.
 * @return A dict of mode to the metrics' dict, in the map's order.
 */

static sp_val *modes_to_val(const struct sp_map *modes)
{
	sp_val *out = spv_dict();
	const char *mode;
	void *metrics;

	SP_MAP_FOREACH(modes, mode, metrics)
		spv_set(out, mode, standard_retrieval_metrics_to_val(static_cast<const struct standard_retrieval_metrics*>(metrics)));

	return out;
}

/**
 * @brief Serializes a report.
 *
 * @param self  Report.
 * @return A dict with "modes", "by_category", "embedding_model" and
 *         "retrieval_policy".
 */

sp_val *standard_retrieval_evaluation_report_to_val(
	const struct standard_retrieval_evaluation_report *self)
{
	sp_val *by_category = spv_dict();
	const char *category;
	void *modes;

	SP_MAP_FOREACH(self->by_category, category, modes)
		spv_set(by_category, category, modes_to_val(static_cast<const struct sp_map*>(modes)));

	return spv_dict_of("modes", modes_to_val(self->modes), "by_category", by_category,
			   "embedding_model",
			   self->embedding_model ? spv_str(self->embedding_model) : NULL,
			   "retrieval_policy", self->retrieval_policy, NULL);
}

/**
 * @brief Writes a report as JSON.
 *
 * @param self  Report.
 * @return The serialized report with sorted keys, indented by two spaces.
 */

char *standard_retrieval_evaluation_report_to_json(
	const struct standard_retrieval_evaluation_report *self)
{
	return sp_json_dumps_ex(standard_retrieval_evaluation_report_to_val(self),
				SP_JSON_SORT_KEYS, 2);
}

/**
 * @brief Writes the overall metrics, one mode per line.
 *
 * @param self  Report.
 * @return Lines of the form "<mode>: R@1=... R@3=... R@5=... MRR=...
 *         exact-section=...", to three decimals, joined by "\n".
 */

char *standard_retrieval_evaluation_report_to_text(
	const struct standard_retrieval_evaluation_report *self)
{
	struct sp_strv *lines = sp_strv_new();
	const char *mode;
	void *value;

	SP_MAP_FOREACH(self->modes, mode, value) {
		const struct standard_retrieval_metrics *metrics = static_cast<const struct standard_retrieval_metrics*>(value);

		sp_strv_push(lines, sp_fmt("%s: R@1=%.3f R@3=%.3f R@5=%.3f MRR=%.3f "
					   "exact-section=%.3f",
					   mode, metrics->recall_at_1, metrics->recall_at_3,
					   metrics->recall_at_5, metrics->mrr,
					   metrics->exact_section_hit_rate));
	}

	return sp_join("\n", lines);
}

/** @brief The rank one labelled query reached, and how long it took. */

struct observation {
	const struct standard_retrieval_evaluation_item *item;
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

static bool relevant(const struct standard_retrieval_evaluation_item *item,
		     const struct standard_search_result *result)
{
	if (sp_strv_contains(item->expected_source_ids, result->source_id))
		return true;

	return item->expected_section && result->section &&
	       sp_streq(result->section, item->expected_section);
}

/**
 * @brief Searches every labelled query in one mode and scores the results.
 *
 * @param retrieval  Retrieval to score.
 * @param items      Vector of struct standard_retrieval_evaluation_item *, not empty.
 * @param mode       Mode to search in.
 * @return The metrics; NULL with a pending error when a search fails.
 */

static struct standard_retrieval_metrics *evaluate_mode(struct standard_retrieval *retrieval,
							const struct sp_vec *items,
							const char *mode)
{
	struct standard_retrieval_search_opts opts = { 0 };
	struct standard_retrieval_metrics *metrics = SP_NEW(struct standard_retrieval_metrics);
	struct observation *observations;
	struct sp_vec *latencies = sp_vec_new();
	int64_t count, hits1 = 0, hits3 = 0, hits5 = 0, structural = 0, structural_hits = 0;
	double mrr = 0.0, comp = 0.0, median;
	size_t i, j, n, p95_index;

	opts.mode = mode;
	opts.limit = spv_int(5);
	opts.expand_cross_references = spv_bool(true);
	observations = SP_NEW_N(struct observation, items->len ? items->len : 1);

	for (i = 0; i < items->len; i++) {
		const struct standard_retrieval_evaluation_item *item = static_cast<const struct standard_retrieval_evaluation_item*>(items->items[i]);
		double started = sp_time_perf_counter(), elapsed;
		struct sp_vec *results;
		int64_t rank = 0;

		results = standard_retrieval_search(retrieval, item->standard_id, item->revision,
						    item->query, &opts);

		if (!results)
			return NULL;

		elapsed = (sp_time_perf_counter() - started) * 1000;

		if (!item->expected_source_ids->len && !item->expected_section) {
			rank = !results->len ? 1 : 0;
		} else {
			for (j = 0; j < results->len; j++) {
				const struct standard_search_result *result = static_cast<const struct standard_search_result*>(results->items[j]);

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
		sp_vec_push(latencies, latency);
	}

	if (comp && isfinite(comp))
		mrr += comp;

	sp_vec_sort(latencies, cmp_double, NULL);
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
 * @param items      Vector of struct standard_retrieval_evaluation_item *.
 * @param modes      Modes to run; NULL for "lexical", "vector" and "hybrid".
 * @return The report; NULL with a pending error on failure.
 * @exception ValueError when @p items is empty, or a search refuses a query.
 * @exception StandardStoreError when the store cannot serve a search.
 */

struct standard_retrieval_evaluation_report *
standard_retrieval_eval_evaluate_retrieval(struct standard_retrieval *retrieval,
					   const struct sp_vec *items,
					   const struct sp_strv *modes)
{
	struct standard_retrieval_evaluation_report *report;
	struct sp_set *names;
	struct sp_strv *categories;
	size_t i, j, m;

	if (!items || !items->len)
		return static_cast<struct standard_retrieval_evaluation_report*>(sp_raise(&ValueError, "retrieval evaluation requires labeled items"));

	if (!modes)
		modes = sp_strv_of("lexical", "vector", "hybrid", NULL);

	report = SP_NEW(struct standard_retrieval_evaluation_report);
	report->modes = sp_map_new();
	report->by_category = sp_map_new();

	for (m = 0; m < modes->len; m++) {
		struct standard_retrieval_metrics *metrics =
			evaluate_mode(retrieval, items, modes->items[m]);

		if (!metrics)
			return NULL;

		sp_map_set(report->modes, modes->items[m], metrics);
	}

	names = sp_set_new();

	for (i = 0; i < items->len; i++)
		sp_set_add(names, ((const struct standard_retrieval_evaluation_item *)
					   items->items[i])->category);

	categories = sp_set_sorted(names);

	for (i = 0; i < categories->len; i++) {
		struct sp_vec *selected = sp_vec_new();
		struct sp_map *by_mode = sp_map_new();

		for (j = 0; j < items->len; j++) {
			const struct standard_retrieval_evaluation_item *item = static_cast<const struct standard_retrieval_evaluation_item*>(items->items[j]);

			if (sp_streq(item->category, categories->items[i]))
				sp_vec_push(selected, (void *)item);
		}

		for (m = 0; m < modes->len; m++) {
			struct standard_retrieval_metrics *metrics =
				evaluate_mode(retrieval, selected, modes->items[m]);

			if (!metrics)
				return NULL;

			sp_map_set(by_mode, modes->items[m], metrics);
		}

		sp_map_set(report->by_category, categories->items[i], by_mode);
	}

	report->embedding_model = retrieval->embedder ? retrieval->embedder->model_id : NULL;
	report->retrieval_policy = standard_retrieval_policy_to_val(retrieval->policy);

	return report;
}
