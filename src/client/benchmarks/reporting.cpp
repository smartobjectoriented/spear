/* SPDX-License-Identifier: Apache-2.0 */
/* Compact JSON/Markdown aggregation for benchmark manifests. */

#include <client/benchmarks/reporting.h>
#include <common/sp_fs.h>

/**
 * @brief The rows of one configuration and task class.
 */

struct group {
	const char *config;     /**< Name of the configuration, as text. */
	const char *task_class; /**< Task class, as text. */
	struct sp_vec *rows;    /**< sp_val * manifest rows. */
};

/**
 * @brief Orders groups by configuration, then by task class.
 *
 * @param a    First group (struct group *).
 * @param b    Second group.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as strcmp().
 */

static int compare_groups(const void *a, const void *b, void *ctx)
{
	const struct group *x = static_cast<const struct group*>(a), *y = static_cast<const struct group*>(b);
	int order = strcmp(x->config, y->config);

	return order ? order : strcmp(x->task_class, y->task_class);
}

/**
 * @brief Orders two doubles held by pointer.
 *
 * @param a    First value (double *).
 * @param b    Second value.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int compare_doubles(const void *a, const void *b, void *ctx)
{
	double x = *(const double *)a, y = *(const double *)b;

	return (x > y) - (x < y);
}

/**
 * @brief Counts the rows whose value under a key is true.
 *
 * @param rows  sp_val * rows.
 * @param key   Key read in each row.
 * @return The number of rows where it counts as true.
 */

static int64_t count_true(const struct sp_vec *rows, const char *key)
{
	int64_t count = 0;
	size_t i;

	for (i = 0; i < rows->len; i++)
		count += spv_truthy(spv_get(static_cast<const sp_val*>(rows->items[i]), key));

	return count;
}

/**
 * @brief Gives the value of a row as text, defaulting when the key is absent.
 *
 * @param row   The row, a dict.
 * @param key   Key read.
 * @param dflt  Text when the key is absent.
 * @return The text of the value.
 */

static const char *text_of(const sp_val *row, const char *key, const char *dflt)
{
	if (!spv_has(row, key))
		return dflt;

	return spv_to_str(spv_get(row, key));
}

/**
 * @brief Aggregates manifest rows, overall and per configuration and task class.
 *
 * The result holds "n", "successes", "functionally_correct", "success_rate",
 * "functional_rate" and "groups": one entry per "<configuration>/<task
 * class>", sorted, with its own counts, rates and the mean and median wall
 * time (None when no row of the group carries a numeric duration). The
 * functional rate is reported beside the success rate: the gap between them
 * is runs that produced the right file without doing the task.
 *
 * Each row gains a "task_success" key, taken from "success", when it has
 * none: older manifests carry only the latter.
 *
 * @param rows  List of manifest rows (dicts); modified as said above.
 * @return The summary dict; NULL with a pending error on failure.
 * @exception AttributeError when a row's "configuration" is not a dict.
 */

sp_val *reporting_aggregate(sp_val *rows)
{
	struct sp_map *index = sp_map_new();
	struct sp_vec *groups = sp_vec_new();
	struct sp_vec *all = sp_vec_new();
	sp_val *row, *result, *group_dict;
	size_t i, n;

	SPV_LIST_FOREACH(rows, row) {
		const char *config = "unknown";
		struct group *group;
		char *key;

		sp_vec_push(all, row);

		if (spv_has(row, "configuration")) {
			sp_val *configuration = spv_get(row, "configuration");

			if (!spv_is_dict(configuration))
				return static_cast<sp_val*>(sp_raise(&AttributeError,
						"'%s' object has no attribute 'get'",
						spv_is_none(configuration) ? "NoneType" : "object"));

			config = text_of(configuration, "name", "unknown");
		}

		key = sp_fmt("%s\x1f%s", config, text_of(row, "task_class", "unknown"));
		group = static_cast<struct group*>(sp_map_get(index, key));

		if (!group) {
			group = SP_NEW(struct group);
			group->config = config;
			group->task_class = text_of(row, "task_class", "unknown");
			group->rows = sp_vec_new();
			sp_map_set(index, key, group);
			sp_vec_push(groups, group);
		}

		sp_vec_push(group->rows, row);
	}

	/* `task_success` is the name; `success` is what older manifests carry. */

	for (i = 0; i < all->len; i++) {
		row = static_cast<sp_val*>(all->items[i]);

		if (!spv_has(row, "task_success"))
			spv_set(row, "task_success", spv_copy(spv_get(row, "success")));
	}

	n = all->len;
	group_dict = spv_dict();
	result = spv_dict_of("n", spv_int((int64_t)n), "successes",
			     spv_int(count_true(all, "success")), "functionally_correct",
			     spv_int(count_true(all, "functionally_correct")), "groups", group_dict,
			     NULL);
	spv_set_float(result, "success_rate",
		      n ? (double)count_true(all, "success") / (double)n : 0.0);

	/*
	 * Reported beside the success rate, never instead of it: the gap between
	 * them is runs that produced the right file without doing the task.
	 */

	spv_set_float(result, "functional_rate",
		      n ? (double)count_true(all, "functionally_correct") / (double)n : 0.0);

	sp_vec_sort(groups, compare_groups, NULL);

	for (i = 0; i < groups->len; i++) {
		struct group *group = static_cast<struct group*>(groups->items[i]);
		struct sp_vec *durations = sp_vec_new();
		int64_t successes = count_true(group->rows, "success");
		int64_t correct = count_true(group->rows, "functionally_correct");
		double total = 0, len = (double)group->rows->len;
		sp_val *mean = NULL, *median = NULL;
		size_t j;

		for (j = 0; j < group->rows->len; j++) {
			sp_val *value = spv_get(static_cast<const sp_val*>(group->rows->items[j]), "duration_seconds");

			if (spv_is_number(value) || spv_is_bool(value)) {
				double *slot = SP_NEW(double);

				*slot = spv_is_bool(value) ? (double)value->u.b
							   : spv_as_float(value, 0);
				total += *slot;
				sp_vec_push(durations, slot);
			}
		}

		if (durations->len) {
			size_t m = durations->len;

			sp_vec_sort(durations, compare_doubles, NULL);
			mean = spv_float(total / (double)m);
			median = spv_float(m % 2 ? *SP_VEC_AT(double, durations, m / 2)
					   : (*SP_VEC_AT(double, durations, m / 2 - 1) +
					      *SP_VEC_AT(double, durations, m / 2)) / 2);
		}

		spv_set(group_dict, sp_fmt("%s/%s", group->config, group->task_class),
			spv_dict_of("n", spv_int((int64_t)group->rows->len), "successes",
				    spv_int(successes), "success_rate",
				    spv_float((double)successes / len), "functionally_correct",
				    spv_int(correct), "functional_rate",
				    spv_float((double)correct / len), "mean_wall_seconds", mean,
				    "median_wall_seconds", median, NULL));
	}

	return result;
}

/**
 * @brief Writes a rate as a percentage with one decimal.
 *
 * @param rate  The rate, 1.0 being every run.
 * @return For instance "33.3%".
 */

static char *percent(double rate)
{
	return sp_fmt("%.1f%%", rate * 100);
}

/**
 * @brief Writes summary.json and summary.md for a set of manifest rows.
 *
 * The directory is created when missing. The JSON file is the aggregate,
 * indented by two with sorted keys; the Markdown file is a table of the
 * groups.
 *
 * @param rows       List of manifest rows (dicts); see reporting_aggregate().
 * @param output     Directory to write into.
 * @param json_path  Receives the path of summary.json. May be NULL.
 * @param md_path    Receives the path of summary.md. May be NULL.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the directory or a file cannot be written.
 */

int reporting_write_report(sp_val *rows, const char *output, const char **json_path,
			   const char **md_path)
{
	struct sp_buf *md = sp_buf_new();
	const char *key;
	char *json_file, *md_file;
	sp_val *summary, *value;

	if (sp_fs_mkdir(output, 0777, true, true) < 0)
		return -1;

	summary = reporting_aggregate(rows);

	if (!summary)
		return -1;

	json_file = sp_path_join(output, "summary.json", NULL);

	if (sp_fs_write_text(json_file,
			     sp_cat(sp_json_dumps_ex(summary, SP_JSON_SORT_KEYS, 2), "\n", NULL)) <
	    0)
		return -1;

	sp_buf_addf(md, "# SPEAR benchmark summary\n\nRuns: %lld\n",
		    (long long)spv_get_int(summary, "n", 0));
	sp_buf_addf(md, "Task successes: %lld (%s)\n",
		    (long long)spv_get_int(summary, "successes", 0),
		    percent(spv_get_float(summary, "success_rate", 0)));
	sp_buf_addf(md, "Functionally correct: %lld (%s)\n\n",
		    (long long)spv_get_int(summary, "functionally_correct", 0),
		    percent(spv_get_float(summary, "functional_rate", 0)));
	sp_buf_add(md, "A gap between the two is runs that left the right file behind "
		       "without doing what the task asked.\n\n");
	sp_buf_add(md, "| configuration/task class | N | task success | functionally correct | "
		       "median wall (s) |\n");
	sp_buf_add(md, "|---|---:|---:|---:|---:|\n");

	SPV_DICT_FOREACH(spv_get(summary, "groups"), key, value) {
		sp_val *median = spv_get(value, "median_wall_seconds");

		sp_buf_addf(md, "| %s | %lld | %s | %s | %s |\n", key,
			    (long long)spv_get_int(value, "n", 0),
			    percent(spv_get_float(value, "success_rate", 0)),
			    percent(spv_get_float(value, "functional_rate", 0)),
			    spv_is_none(median) ? "—" : sp_fmt("%.2f", spv_as_float(median, 0)));
	}

	md_file = sp_path_join(output, "summary.md", NULL);

	if (sp_fs_write_text(md_file, sp_buf_str(md)) < 0)
		return -1;

	if (json_path)
		*json_path = json_file;

	if (md_path)
		*md_path = md_file;

	return 0;
}
