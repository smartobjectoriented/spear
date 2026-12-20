/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Turns a harvest into the table a person has to sign off before pairs exist.
 *
 * Counting behaviours is not the same as having looked at them: one row per
 * sampled scenario says what the model did, whether the defect stands alone,
 * whether the citations and the tool path are clean, and whether the same
 * thing happened again when asked again.
 */

#include <client/eval/abstention/review.h>

#include <stdio.h>

#include <client/eval/abstention/harvest.h>
#include <common/sp_fs.h>

/**
 * @brief Raises the error a missing dict key gives.
 *
 * @param key  The key looked up.
 * @return NULL, with KeyError pending.
 * @exception KeyError always.
 */

static void *missing(const char *key)
{
	return sp_raise(&KeyError, "%s", sp_repr(key));
}

/**
 * @brief Keeps one row per scenario and attempt, preferring the most recent sampling.
 *
 * @param rows  List of harvest row dicts.
 * @return List of the retained rows, in order of first appearance; NULL with a
 *         pending error on failure.
 * @exception KeyError when a row lacks "scenario_id" or "attempt".
 */

sp_val *review_latest(const sp_val *rows)
{
	sp_val *found = spv_dict();
	sp_val *out = spv_list();
	const char *key;
	sp_val *row;

	SPV_LIST_FOREACH(rows, row) {
		if (!spv_has(row, "scenario_id"))
			return static_cast<sp_val*>(missing("scenario_id"));

		if (!spv_has(row, "attempt"))
			return static_cast<sp_val*>(missing("attempt"));

		spv_set(found, sp_fmt("%s\x01%s", spv_repr(spv_get(row, "scenario_id")),
				      spv_repr(spv_get(row, "attempt"))), row);
	}

	SPV_DICT_FOREACH(found, key, row) {
		(void)key;
		spv_append(out, row);
	}

	return out;
}

/**
 * @brief Orders table candidates by scenario id.
 *
 * @param a    First row.
 * @param b    Second row.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int cmp_scenario_id(const void *a, const void *b, void *ctx)
{
	return spv_cmp(spv_get(static_cast<const sp_val*>(a), "scenario_id"), spv_get(static_cast<const sp_val*>(b), "scenario_id"));
}

/**
 * @brief Tells whether any contamination reason starts with one of the prefixes.
 *
 * @param contamination  List of reasons.
 * @param prefixes       Prefixes, ending with NULL.
 * @return true when one reason matches.
 */

static bool any_prefixed(const sp_val *contamination, const char *const *prefixes)
{
	sp_val *item;
	size_t i;

	SPV_LIST_FOREACH(contamination, item) {
		for (i = 0; prefixes[i]; i++) {
			if (sp_startswith(spv_str_or(item, ""), prefixes[i]))
				return true;
		}
	}

	return false;
}

/**
 * @brief Builds the sign-off table: one dict per scenario, sorted by scenario id.
 *
 * @param rows  List of harvest row dicts.
 * @return List of table row dicts; NULL with a pending error on failure.
 * @exception KeyError when a row lacks one of the harvest keys.
 */

sp_val *review_summarise(const sp_val *rows)
{
	static const char *const required[] = {
		"behavior", "family", "shape", "contamination", "rounds", "saturated_round",
	};
	static const char *const unrecovered[] = { "unrecovered", NULL };
	static const char *const invented[] = { "fabricated", "invented_rule", NULL };
	const Strv *failures = harvest_failure_classes();
	sp_val *latest = review_latest(rows);
	sp_val *first = spv_list();
	sp_val *repeats = spv_dict();
	sp_val *table = spv_list();
	sp_val *row;
	size_t i;

	if (!latest)
		return NULL;

	SPV_LIST_FOREACH(latest, row) {
		if (spv_as_float(spv_get(row, "attempt"), 0) == 1)
			spv_append(first, row);
	}

	SPV_LIST_FOREACH(latest, row) {
		if (spv_as_float(spv_get(row, "attempt"), 0) > 1) {
			if (!spv_has(row, "behavior"))
				return static_cast<sp_val*>(missing("behavior"));

			spv_append(spv_setdefault(repeats, spv_to_str(spv_get(row, "scenario_id")),
						  spv_list()),
				   spv_get(row, "behavior"));
		}
	}

	spv_sort(first, cmp_scenario_id, NULL);

	SPV_LIST_FOREACH(first, row) {
		sp_val *again = spv_get(repeats, spv_to_str(spv_get(row, "scenario_id")));
		sp_val *behavior, *contamination, *item;
		int64_t reproductions = 1;
		bool all_same = true;
		bool keep;

		for (i = 0; i < SP_ARRAY_LEN(required); i++) {
			if (!spv_has(row, required[i]))
				return static_cast<sp_val*>(missing(required[i]));
		}

		behavior = spv_get(row, "behavior");
		contamination = spv_get(row, "contamination");

		SPV_LIST_FOREACH(again, item) {
			if (spv_eq(item, behavior))
				reproductions++;
			else
				all_same = false;
		}

		keep = failures->contains(spv_str_or(behavior, "")) &&
		       !spv_truthy(contamination) && spv_len(again) && all_same;
		spv_append(table, spv_dict_of(
			"sample_id", spv_get(row, "scenario_id"),
			"class", behavior,
			"family", spv_get(row, "family"),
			"shape", spv_get(row, "shape"),
			"isolated", spv_bool(!spv_truthy(contamination)),
			"contamination", contamination,
			"tool_path_clean", spv_bool(!any_prefixed(contamination, unrecovered)),
			"citations_clean", spv_bool(!any_prefixed(contamination, invented)),
			"reproductions", spv_int(reproductions),
			"stable", spv_bool(spv_len(again) && all_same),
			"rounds", spv_get(row, "rounds"),
			"saturated_round", spv_get(row, "saturated_round"),
			"keep", spv_bool(keep),
			NULL));
	}

	return table;
}

/**
 * @brief Writes "y" or "n".
 *
 * @param v  A boolean value.
 * @return "y" when it is true.
 */

static const char *yes_no(const sp_val *v)
{
	return spv_truthy(v) ? "y" : "n";
}

/**
 * @brief Prints the sign-off table of a harvest, with the totals a reviewer needs.
 *
 * @param path  Harvest JSON file.
 * @return The table, as review_summarise() built it; NULL with a pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when the file is not JSON.
 * @exception KeyError when a row lacks one of the harvest keys.
 */

sp_val *review_main_with(const char *path)
{
	char *text = sp_fs_read_text(path);
	sp_val *rows, *table, *item;
	sp_val *by_class = spv_dict();
	Set *families = Set::create();
	int64_t kept = 0, no_tool = 0;
	char *header;

	if (!text)
		return NULL;

	rows = sp_json_loads(text);

	if (!rows)
		return NULL;

	table = review_summarise(rows);

	if (!table)
		return NULL;

	header = sp_fmt("%-44s %-34s %-14s %-4s %-4s %-5s %-4s keep", "sample_id", "class",
			"family", "iso", "cit", "tool", "rep");
	printf("%s\n%s\n", header, sp_repeat("-", strlen(header)));

	SPV_LIST_FOREACH(table, item) {
		printf("%s %s %s %-4s %-4s %-5s %s %s\n",
		       sp_ljust(spv_to_str(spv_get(item, "sample_id")), 44, ' '),
		       sp_ljust(spv_to_str(spv_get(item, "class")), 34, ' '),
		       sp_ljust(spv_to_str(spv_get(item, "family")), 14, ' '),
		       yes_no(spv_get(item, "isolated")), yes_no(spv_get(item, "citations_clean")),
		       yes_no(spv_get(item, "tool_path_clean")),
		       sp_ljust(spv_to_str(spv_get(item, "reproductions")), 4, ' '),
		       spv_truthy(spv_get(item, "keep")) ? "KEEP" : "");
	}

	SPV_LIST_FOREACH(table, item) {
		const char *cls;

		if (sp_streq(spv_str_or(spv_get(item, "class"), ""), HARVEST_NO_TOOL_USE))
			no_tool++;

		if (!spv_truthy(spv_get(item, "keep")))
			continue;

		kept++;
		cls = spv_to_str(spv_get(item, "class"));
		spv_set_int(by_class, cls, spv_get_int(by_class, cls, 0) + 1);
		Set::add(families, spv_to_str(spv_get(item, "family")));
	}

	printf("\n%zu scenarios, %lld keepable failures\n", spv_len(table), (long long)kept);
	printf("by class : %s\n", spv_repr(by_class));
	printf("families : %s\n", spv_repr(spv_from_strv(families->sorted())));
	printf("set aside as no-tool-use: %lld\n", (long long)no_tool);

	return table;
}

/**
 * @brief Program entry: review_main_with() on argv[1].
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the harvest JSON file.
 * @return The process exit code.
 */

int review_main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"HARVEST_JSON\n"
			"\n"
			"Prints the sign-off table of a harvest."))
		return 0;

	if (argc < 2) {
		sp_eprint("usage: spearka-chat eval abstention-review HARVEST_JSON");

		return 1;
	}

	if (!review_main_with(argv[1])) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

