/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Retrieval-only eval harness: measures what actually lands in the prompt,
 * without ever calling the model.
 *
 * Metric: recall@k, whether a question saw at least one of its expected files
 * in the injected context, measured after truncation to the context budget.
 */

#include <math.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_search.h>
#include <client/eval/run_eval.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_fs.h>
#include <common/sp_time.h>

/**
 * @brief Gives the directory of the eval programs in the application tree.
 *
 * @return The eval directory.
 */

const char *run_eval_here(void)
{
	static const char *here;

	if (!here)
		here = sp_app_file("eval");

	return here;
}

/**
 * @brief Pads a text with spaces to a width counted in characters.
 *
 * @param text   The text.
 * @param width  Characters wanted at least.
 * @return The text, left-aligned.
 */

static char *ljust(const char *text, size_t width)
{
	size_t len = sp_cplen(text);

	return len >= width ? sp_strdup(text) : sp_cat(text, sp_repeat(" ", width - len), NULL);
}

/**
 * @brief Writes a rate as a whole percentage, right-aligned.
 *
 * @param rate   The rate, 1.0 being all.
 * @param width  Characters of the field.
 * @return For instance "     83%".
 */

static char *percent(double rate, int width)
{
	return sp_fmt("%*s", width, sp_fmt("%.0f%%", rate * 100));
}

/**
 * @brief Reads the value following an option in the arguments.
 *
 * @param argv  The arguments after the program name.
 * @param name  The option.
 * @param dflt  Answer when the option is absent.
 * @return The value; NULL with a pending error when the option is the last
 *         argument.
 * @exception IndexError "list index out of range".
 */

static const char *option(const Strv *argv, const char *name, const char *dflt)
{
	ssize_t at = Strv::index(argv, name);

	if (at < 0)
		return dflt;

	if ((size_t)at + 1 >= argv->len)
		return static_cast<const char*>(sp_raise(&IndexError, "list index out of range"));

	return argv->items[at + 1];
}

/**
 * @brief Runs the eval once the arguments are known.
 *
 * @param coll_name       Collection to query.
 * @param questions_file  The question set.
 * @param out_json        File for the per-question rows; NULL for none.
 * @return 0; -1 with a pending error on failure.
 */

static int run(const char *coll_name, const char *questions_file, const char *out_json)
{
	static const char *const kinds[] = { "prose", "identifier", "path" };
	VectorStore *store;
	VectorCollection *col;
	sp_val *questions, *rows = spv_list(), *by = spv_dict(), *e, *r;
	double total_ms = 0, max_ms = 0;
	int64_t hits = 0, misses = 0;
	char *text;
	size_t i;

	text = sp_fs_read_text(questions_file);

	if (!text)
		return -1;

	questions = sp_json_loads(text);

	if (!questions && sp_err())
		return -1;

	store = VectorStore::open(chat_settings_db_path());

	if (!store)
		return -1;

	col = VectorStore::get_collection(store, coll_name);

	if (!col)
		return -1;

	SPV_LIST_FOREACH(questions, e) {
		Set *seen = NULL;
		sp_val *row, *expect, *f;
		bool hit = false;
		double t0, dt;

		if (!spv_has(e, "q") || !spv_has(e, "expect") || !spv_has(e, "kind"))
			return SP_RAISE_INT(&KeyError, "%s",
					    !spv_has(e, "q") ? "'q'"
					    : !spv_has(e, "expect") ? "'expect'" : "'kind'");

		t0 = sp_time_perf_counter();

		if (!corpus_search_retrieve_context(corpus_search_single(col),
						    spv_get_str(e, "q"), CORPUS_SEARCH_TOP_K,
						    &seen))
			return -1;

		dt = (sp_time_perf_counter() - t0) * 1000;
		total_ms += dt;

		if (dt > max_ms || !spv_len(rows))
			max_ms = dt;

		expect = spv_get(e, "expect");

		SPV_LIST_FOREACH(expect, f) {
			if (spv_is_str(f) && seen && Set::has(seen, spv_as_str(f)))
				hit = true;
		}

		row = spv_copy(e);
		spv_set_bool(row, "hit", hit);
		spv_set_int(row, "n_files", seen ? (int64_t)Set::len(seen) : 0);
		spv_set_float(row, "ms", round(dt * 10) / 10);
		spv_append(rows, row);
		spv_append(spv_setdefault(by, spv_to_str(spv_get(e, "kind")), spv_list()),
			   spv_bool(hit));
	}

	printf("\ncollection: %s   TOP_K=%d   MAX_CONTEXT_CHARS=%d\n", coll_name,
	       CORPUS_SEARCH_TOP_K, CORPUS_SEARCH_MAX_CONTEXT_CHARS);
	printf("%-12s %9s   %3s\n", "class", "recall@k", "n");
	printf("%s\n", sp_repeat("-", 30));

	for (i = 0; i < SP_ARRAY_LEN(kinds); i++) {
		sp_val *h = spv_get(by, kinds[i]), *item;
		int64_t sum = 0;

		if (!spv_len(h))
			continue;

		SPV_LIST_FOREACH(h, item)
			sum += spv_truthy(item);

		printf("%-12s %s   %3zu\n", kinds[i], percent((double)sum / (double)spv_len(h), 8),
		       spv_len(h));
	}

	SPV_LIST_FOREACH(rows, r) {
		if (spv_get_bool(r, "hit"))
			hits++;
		else
			misses++;
	}

	if (!spv_len(rows))
		return SP_RAISE_INT(&ZeroDivisionError, "division by zero");

	printf("%s\n", sp_repeat("-", 30));
	printf("%-12s %s   %3zu\n", "GLOBAL", percent((double)hits / (double)spv_len(rows), 8),
	       spv_len(rows));
	printf("\nlatency: %.0f ms/query (max %.0f ms)\n", total_ms / (double)spv_len(rows), max_ms);

	if (misses) {
		printf("\nmisses (%lld):\n", (long long)misses);

		SPV_LIST_FOREACH(rows, r) {
			if (spv_get_bool(r, "hit"))
				continue;

			printf("  [%s] %s -> %s\n", ljust(spv_str_or(spv_get(r, "kind"), ""), 10),
			       ljust(sp_cpslice(spv_str_or(spv_get(r, "q"), ""), 0, 52), 54),
			       spv_to_str(spv_at(spv_get(r, "expect"), 0)));
		}
	}

	if (out_json) {
		if (sp_fs_write_text(out_json, sp_json_dumps_ex(rows, SP_JSON_UNICODE, 1)) < 0)
			return -1;

		printf("\ndetails -> %s\n", out_json);
	}

	return 0;
}

/**
 * @brief Entry point of the retrieval eval.
 *
 * Options: --collection NAME, --questions FILE, --json FILE. Prints the
 * recall per question class and overall, the latency, and the misses;
 * --json also writes one row per question.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 1 when the collection or the question set is not
 *         named or the run fails.
 */

int run_eval_main(int argc, char **argv)
{
	Strv *args = Strv::from_argv(argc - 1, argv + 1);
	const char *coll_name = sp_env_get("SPEAR_EVAL_COLLECTION", NULL);
	const char *questions_file = sp_env_get("SPEAR_EVAL_QUESTIONS", NULL);
	const char *out_json;
	int status;

	if (sp_app_help(argc, argv,
			"--collection NAME --questions FILE [--json FILE]\n"
			"\n"
			"Retrieval-only evaluation: recall per question class, latency and\n"
			"misses. SPEAR_EVAL_COLLECTION and SPEAR_EVAL_QUESTIONS stand for the\n"
			"first two options."))
		return 0;

	coll_name = option(args, "--collection", coll_name);

	if (!sp_err())
		questions_file = option(args, "--questions", questions_file);

	if (sp_err()) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	if (sp_empty(coll_name) || sp_empty(questions_file)) {
		fprintf(stderr, "run_eval: name the collection and the question set "
				"(--collection/--questions or SPEAR_EVAL_COLLECTION/"
				"SPEAR_EVAL_QUESTIONS)\n");

		return 1;
	}

	out_json = option(args, "--json", NULL);
	status = sp_err() ? -1 : run(coll_name, questions_file, out_json);
	fflush(stdout);

	if (status < 0) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}
