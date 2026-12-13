/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Benchmarks for workspace knowledge exposure: what a turn is shown of a
 * store, whether a model finds the right record from an index, and the
 * latency of the store operations. The records are invented.
 */

#include <pthread.h>

#include <client/eval/knowledge/knowledge_bench.h>
#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

static const struct knowledge_bench_fact facts[] = {
	{ KIND_PROJECT_FACT, "thermal driver",
	  "The thermal sensor driver lives in drivers/hwmon/tmp_sense.c." },
	{ KIND_BUILD_FACT, "boot image",
	  "The boot image is assembled by the image-boot recipe in build/meta-boot." },
	{ KIND_ARCHITECTURE_FACT, "rt link",
	  "The Linux side talks to the real-time core through RPMsg channels." },
	{ KIND_COMPONENT_RELATION, "display stack",
	  "The display stack depends on the lvgl port in libs/gfx." },
	{ KIND_DECISION, "logging backend",
	  "The team replaced the ring-buffer logger with the trace framework in 2025." },
	{ KIND_COMMAND_KNOWLEDGE, "parser regression",
	  "make test-parser reproduces the parser regression in under a minute." },
	{ KIND_PROJECT_FACT, "firmware entry",
	  "The firmware entry point is src/main.c, function board_main." },
	{ KIND_BUILD_FACT, "flash layout",
	  "The flash partition layout is defined in board/partitions.csv." },
	{ KIND_ARCHITECTURE_FACT, "update scheme",
	  "Firmware updates use an A/B slot scheme with a rollback counter." },
	{ KIND_COMPONENT_RELATION, "modem service",
	  "The modem service needs the power manager to be running first." },
};

static const struct knowledge_bench_case cases[] = {
	{ "Where is the code that reads the temperature sensor?", 0 },
	{ "Which recipe builds the image the board boots from?", 1 },
	{ "How does Linux exchange messages with the realtime cores?", 2 },
	{ "What graphics library does the screen code rely on?", 3 },
	{ "Which tracing mechanism should new log statements go through?", 4 },
	{ "What is the quickest way to reproduce the parsing bug?", 5 },
	{ "Where does execution start when the device powers on?", 6 },
	{ "Where are the sizes of the storage partitions declared?", 7 },
	{ "How does an update recover if the new version fails to start?", 8 },
	{ "What has to be started before the cellular service?", 9 },
};

static pthread_once_t once = PTHREAD_ONCE_INIT;
static struct sp_vec *fact_table;
static struct sp_vec *case_table;

/**
 * @brief Fills the shared tables of facts and cases.
 */

static void build_tables(void)
{
	size_t i;

	fact_table = sp_vec_new();
	case_table = sp_vec_new();

	for (i = 0; i < SP_ARRAY_LEN(facts); i++)
		sp_vec_push(fact_table, (void *)&facts[i]);

	for (i = 0; i < SP_ARRAY_LEN(cases); i++)
		sp_vec_push(case_table, (void *)&cases[i]);
}

/**
 * @brief Orders two doubles held by pointer.
 *
 * @param a    First value (double *).
 * @param b    Second value.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int compare_seconds(const void *a, const void *b, void *ctx)
{
	double x = *(const double *)a, y = *(const double *)b;

	return (x > y) - (x < y);
}

/**
 * @brief Gives the median of a series of durations.
 *
 * @param values  The durations (double *), at least one.
 * @return The middle value, or the mean of the two middle ones.
 */

static double median(const struct sp_vec *values)
{
	struct sp_vec *sorted = sp_vec_copy(values);
	size_t n = sorted->len;

	sp_vec_sort(sorted, compare_seconds, NULL);

	if (n % 2)
		return *SP_VEC_AT(double, sorted, n / 2);

	return (*SP_VEC_AT(double, sorted, n / 2 - 1) + *SP_VEC_AT(double, sorted, n / 2)) / 2;
}

/**
 * @brief Gives the largest of a series of durations.
 *
 * @param values  The durations (double *), at least one.
 * @return The maximum.
 */

static double maximum(const struct sp_vec *values)
{
	double best = *SP_VEC_AT(double, values, 0);
	size_t i;

	for (i = 1; i < values->len; i++) {
		if (*SP_VEC_AT(double, values, i) > best)
			best = *SP_VEC_AT(double, values, i);
	}

	return best;
}

/**
 * @brief Records one duration in the series of a key.
 *
 * @param rows     Key -> series (struct sp_vec * of double *).
 * @param key      The key.
 * @param seconds  The duration.
 */

static void record(struct sp_map *rows, const char *key, double seconds)
{
	double *slot = SP_NEW(double);

	*slot = seconds;
	sp_vec_push(static_cast<struct sp_vec*>(sp_map_get(rows, key)), slot);
}

/**
 * @brief Posts a JSON body and reads the JSON answer.
 *
 * @param url      Address posted to.
 * @param body     The request body.
 * @param timeout  Seconds allowed.
 * @return The decoded answer; NULL with a pending error on failure.
 * @exception HTTPStatusError when the server answers with an error status.
 */

static sp_val *post_json(const char *url, const sp_val *body, double timeout)
{
	struct sp_http_resp *response = sp_http_post_json(url, body, NULL, timeout);

	if (!response || sp_http_raise_for_status(response) < 0)
		return NULL;

	return sp_http_resp_json(response);
}

/**
 * @brief Strips the trailing slashes of a base URL.
 *
 * @param url  The URL; NULL raises as calling a method on None does.
 * @return The URL without trailing slashes; NULL with a pending error.
 * @exception AttributeError when the URL is NULL.
 */

static char *base_url(const char *url)
{
	if (!url)
		return static_cast<char*>(sp_raise(&AttributeError, "'NoneType' object has no attribute 'rstrip'"));

	return sp_rstrip_chars(url, "/");
}

/**
 * @brief Gives the directory of this bench in the application tree.
 *
 * @return The directory, two levels below the application directory.
 */

const char *knowledge_bench_here(void)
{
	static const char *here;

	if (!here)
		here = sp_app_file("eval/knowledge");

	return here;
}

/**
 * @brief Gives the ten invented facts.
 *
 * @return The shared table (struct knowledge_bench_fact *); not to be modified.
 */

const struct sp_vec *knowledge_bench_facts(void)
{
	pthread_once(&once, build_tables);

	return fact_table;
}

/**
 * @brief Gives the labelled discovery cases, one per fact.
 *
 * @return The shared table (struct knowledge_bench_case *); not to be modified.
 */

const struct sp_vec *knowledge_bench_cases(void)
{
	pthread_once(&once, build_tables);

	return case_table;
}

/**
 * @brief Fills a workspace of a store with user-confirmed records.
 *
 * The facts come first; past them, a record is a project fact about an
 * invented module numbered by its index.
 *
 * @param store      Store to write into.
 * @param workspace  Workspace identifier.
 * @param size       Number of records to add.
 * @return The records as stored (struct record *), in order; NULL with a
 *         pending error on failure.
 * @exception KnowledgeError when the store refuses a record.
 */

struct sp_vec *knowledge_bench_records(struct knowledge_store *store, const char *workspace,
				       int64_t size)
{
	struct sp_vec *found = sp_vec_new();
	int64_t index;

	for (index = 0; index < size; index++) {
		struct record *item;
		const char *subject, *statement;
		enum kind kind;

		if (index < (int64_t)SP_ARRAY_LEN(facts)) {
			kind = facts[index].kind;
			subject = facts[index].subject;
			statement = facts[index].statement;
		} else {
			kind = KIND_PROJECT_FACT;
			subject = sp_fmt("module m%03lld", (long long)index);
			statement = sp_fmt("Module m%03lld is maintained by team %lld and lives in "
					   "src/modules/m%03lld/.",
					   (long long)index, (long long)(index % 7), (long long)index);
		}

		item = knowledge_store_add(store, workspace, kind, subject, statement,
					   PROVENANCE_USER_CONFIRMED, NULL);

		if (!item)
			return NULL;

		sp_vec_push(found, item);
	}

	return found;
}

/**
 * @brief Counts tokens with the harness's own estimate.
 *
 * @param ctx   Unused.
 * @param text  The text.
 * @return The estimate.
 */

static int64_t estimate_tokens(void *ctx, const char *text)
{
	return workspace_knowledge_estimate(text);
}

/**
 * @brief Counts tokens with a model server's tokenizer.
 *
 * @param ctx   Base URL of the server, a string.
 * @param text  The text.
 * @return The number of tokens; -1 with a pending error on failure.
 * @exception KeyError when the answer holds no "tokens".
 */

static int64_t endpoint_tokens(void *ctx, const char *text)
{
	char *url = base_url(static_cast<const char*>(ctx));
	sp_val *answer;

	if (!url)
		return -1;

	answer = post_json(sp_cat(url, "/tokenize", NULL),
			   spv_dict_of("content", spv_str(text), NULL), 30);

	if (!answer)
		return -1;

	if (!spv_has(answer, "tokens"))
		return SP_RAISE_INT(&KeyError, "'tokens'");

	return (int64_t)spv_len(spv_get(answer, "tokens"));
}

/**
 * @brief Chooses how tokens are counted.
 *
 * @param url  Base URL of a model server whose /tokenize endpoint counts;
 *             NULL or "" for the harness's own estimate.
 * @param ctx  Receives the context to pass to the function returned.
 * @return The counting function. The endpoint variant raises what the HTTP
 *         request raises, and KeyError when the answer holds no "tokens".
 */

knowledge_bench_count_fn knowledge_bench_counter(const char *url, void **ctx)
{
	if (sp_empty(url)) {
		*ctx = NULL;

		return estimate_tokens;
	}

	*ctx = (void *)url;

	return endpoint_tokens;
}

/**
 * @brief Prints what each store size costs in full, selected, and with one record shown.
 *
 * @param url  As knowledge_bench_counter().
 * @return 0; -1 with a pending error on failure.
 */

int knowledge_bench_tokens_bench(const char *url)
{
	static const int64_t sizes[] = { 5, 10, 25, 50, 100 };
	void *ctx;
	knowledge_bench_count_fn count = knowledge_bench_counter(url, &ctx);
	size_t s, i;

	printf("tokens (%s):\n", sp_empty(url) ? "estimate, chars/3" : "model tokenizer");
	printf("  records  mode     all-in-full  selection  +1-shown  saving\n");

	for (s = 0; s < SP_ARRAY_LEN(sizes); s++) {
		struct knowledge_store *store = knowledge_store_new(":memory:", NULL, false, NULL,
								    NULL);
		struct sp_buf *all = sp_buf_new();
		struct selection *selection;
		struct sp_vec *listed, *history;
		struct record *first;
		int64_t everything, shown, one;

		if (!store)
			return -1;

		listed = knowledge_bench_records(store, "bench", sizes[s]);

		if (!listed)
			return -1;

		sp_buf_add(all, WORKSPACE_KNOWLEDGE_HEADER);

		for (i = 0; i < listed->len; i++) {
			sp_buf_add(all, workspace_knowledge_full(static_cast<const struct record*>(listed->items[i])));
			sp_buf_add(all, "\n");
		}

		everything = count(ctx, sp_buf_str(all));

		if (everything < 0)
			return -1;

		selection = workspace_knowledge_select(listed, "");

		if (!selection)
			return -1;

		shown = count(ctx, selection->text);

		if (shown < 0)
			return -1;

		first = static_cast<struct record*>(listed->items[0]);
		history = knowledge_store_history(store, "bench", first->record_id);

		if (!history)
			return -1;

		one = count(ctx, workspace_knowledge_detail(first, history));

		if (one < 0)
			return -1;

		one += shown;

		if (everything == 0)
			return SP_RAISE_INT(&ZeroDivisionError, "division by zero");

		printf("  %7lld  %-7s  %11lld  %9lld  %8lld  %5.0f%%\n", (long long)sizes[s],
		       selection->mode, (long long)everything, (long long)shown, (long long)one,
		       100 * (1 - (double)shown / (double)everything));
		knowledge_store_close(store);
	}

	return 0;
}

/**
 * @brief Asks a model one question, deterministically, for a short answer.
 *
 * @param url       Base URL of an OpenAI-compatible server.
 * @param name      Model name.
 * @param system    System prompt.
 * @param question  User message.
 * @return The answer's text, "" when the model gave none; NULL with a
 *         pending error when the request fails or its answer is malformed.
 */

char *knowledge_bench_ask(const char *url, const char *name, const char *system,
			  const char *question)
{
	char *base = base_url(url);
	sp_val *body, *reply, *message;

	if (!base)
		return NULL;

	/*
	 * The answer is a short name: with reasoning on, the model spends the
	 * whole token cap thinking and answers nothing.
	 */

	body = spv_dict_of(
		"model", spv_str(name), "temperature", spv_int(0), "max_tokens", spv_int(30),
		"chat_template_kwargs", spv_dict_of("enable_thinking", spv_bool(false), NULL),
		"messages",
		spv_list_of(2,
			    spv_dict_of("role", spv_str("system"), "content", spv_str(system),
					NULL),
			    spv_dict_of("role", spv_str("user"), "content", spv_str(question),
					NULL)),
		NULL);
	reply = post_json(sp_cat(base, "/v1/chat/completions", NULL), body, 120);

	if (!reply)
		return NULL;

	message = spv_get(spv_at(spv_get(reply, "choices"), 0), "message");

	if (!spv_is_dict(message) || !spv_has(message, "content"))
		return static_cast<char*>(sp_raise(&KeyError, "'content'"));

	return sp_strdup(spv_str_or(spv_get(message, "content"), ""));
}

/**
 * @brief Prints how often a model picks the right record from an index.
 *
 * For 10, 25, 50 and 100 records, the index is forced whatever the size:
 * what is measured is whether the index alone leads to the right record.
 * Mistakes are listed by subject.
 *
 * @param url    Base URL of an OpenAI-compatible server.
 * @param name   Model name.
 * @param chars  Characters of the statement an index line carries.
 * @return 0; -1 with a pending error on failure.
 */

int knowledge_bench_discovery_bench(const char *url, const char *name, int64_t chars)
{
	static const int64_t sizes[] = { 10, 25, 50, 100 };
	size_t s, i, j;

	printf("discovery (which record would be shown in full first; index lines carry "
	       "%lld characters of the statement):\n",
	       (long long)chars);

	for (s = 0; s < SP_ARRAY_LEN(sizes); s++) {
		struct knowledge_store *store = knowledge_store_new(":memory:", NULL, false, NULL,
								    NULL);
		struct sp_strv *mistakes = sp_strv_new();
		struct sp_vec *listed;
		int64_t right = 0;
		char *text;

		if (!store)
			return -1;

		listed = knowledge_bench_records(store, "bench", sizes[s]);

		if (!listed)
			return -1;

		/*
		 * Forced to the index, whatever the size: what is measured is
		 * whether the index alone leads to the right record.
		 */

		text = sp_cat(WORKSPACE_KNOWLEDGE_HEADER, "Records, by id:\n",
			      workspace_knowledge_index(listed, chars), NULL);

		for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
			const struct record *target = static_cast<const struct record*>(listed->items[cases[i].target]);
			struct sp_strv *found;
			const char *chosen, *picked;
			char *answer;

			answer = knowledge_bench_ask(
				url, name,
				sp_cat("You are a coding agent working in a software project.", text,
				       NULL),
				sp_cat(cases[i].question,
				       "\n\nWhich record id would you read in full to answer this? "
				       "Reply with the id only.",
				       NULL));

			if (!answer)
				return -1;

			found = sp_re_findall_p("k-[0-9a-f]{12}", 0, answer);
			chosen = found && found->len ? found->items[0]
						     : sp_cpslice(sp_strip(answer), 0, 20);

			if (sp_streq(chosen, target->record_id)) {
				right++;
				continue;
			}

			picked = chosen;

			for (j = 0; j < listed->len; j++) {
				const struct record *r = static_cast<const struct record*>(listed->items[j]);

				if (sp_streq(r->record_id, chosen)) {
					picked = r->subject;
					break;
				}
			}

			sp_strv_push(mistakes, sp_fmt("%s: chose %s, expected %s",
						      sp_repr(sp_cpslice(cases[i].question, 0, 55)),
						      sp_repr(picked), sp_repr(target->subject)));
		}

		printf("  %3lld records: %lld/%zu correct\n", (long long)sizes[s], (long long)right,
		       SP_ARRAY_LEN(cases));

		for (i = 0; i < mistakes->len; i++)
			printf("      %s\n", mistakes->items[i]);

		knowledge_store_close(store);
	}

	return 0;
}

/**
 * @brief Runs one round of the latency bench, in a directory it removes.
 *
 * @param rows  Key -> series of durations, extended by this round.
 * @return 0; -1 with a pending error on failure.
 */

static int latency_round(struct sp_map *rows)
{
	static const enum lifecycle active_only[] = { LIFECYCLE_ACTIVE };
	struct knowledge_store *store;
	struct source_ref *source;
	struct sp_vec *listed, *active, *history, *sources = sp_vec_new();
	struct record *item;
	const char *why;
	char *directory, *path;
	double clock;
	int index;

	directory = sp_fs_mkdtemp("tmp", NULL, NULL);

	if (!directory)
		return -1;

	path = sp_path_join(directory, "knowledge.sqlite3", NULL);

	if (sp_fs_write_text(sp_path_join(directory, "Makefile", NULL), "all: firmware.elf\n") < 0)
		return -1;

	store = knowledge_store_new(path, NULL, false, NULL, NULL);

	if (!store)
		return -1;

	listed = knowledge_bench_records(store, "bench", 100);

	if (!listed)
		return -1;

	source = workspace_knowledge_source_evidence(directory, "Makefile", "all: firmware.elf",
						     NULL, &why);
	sp_vec_push(sources, source);

	for (index = 0; index < 20; index++) {
		if (!knowledge_store_add(store, "bench", KIND_BUILD_FACT,
					 sp_fmt("target %d", index),
					 sp_fmt("Target %d builds firmware.elf.", index),
					 PROVENANCE_PROJECT_SOURCE,
					 SP_TEMP(struct knowledge_store_add_opts, { .sources = sources })))
			return -1;
	}

	knowledge_store_close(store);

	clock = sp_time_perf_counter();
	store = knowledge_store_new(path, NULL, false, NULL, NULL);
	record(rows, "open", sp_time_perf_counter() - clock);

	if (!store)
		return -1;

	clock = sp_time_perf_counter();
	active = knowledge_store_list(store, "bench", active_only, 1);
	record(rows, "query", sp_time_perf_counter() - clock);

	if (!active)
		return -1;

	clock = sp_time_perf_counter();

	if (!knowledge_store_validate(store, "bench", directory))
		return -1;

	record(rows, "stale check", sp_time_perf_counter() - clock);

	clock = sp_time_perf_counter();

	if (!workspace_knowledge_select(active, "who owns module m042?"))
		return -1;

	record(rows, "render", sp_time_perf_counter() - clock);

	clock = sp_time_perf_counter();
	item = knowledge_store_get(store, "bench",
				   ((struct record *)listed->items[3])->record_id);

	if (!item && sp_err())
		return -1;

	history = knowledge_store_history(store, "bench",
					  ((struct record *)listed->items[3])->record_id);

	if (!history || !workspace_knowledge_detail(item, history))
		return -1;

	record(rows, "detail", sp_time_perf_counter() - clock);

	clock = sp_time_perf_counter();

	if (!knowledge_store_add(store, "bench", KIND_DECISION, "bench", "A decision.",
				 PROVENANCE_USER_CONFIRMED, NULL))
		return -1;

	record(rows, "write", sp_time_perf_counter() - clock);
	knowledge_store_close(store);

	return sp_fs_rmtree(directory, false);
}

/**
 * @brief Prints the median and maximum latency of the store operations.
 *
 * Five runs on a store of 120 records, 20 of them bound to a file: open,
 * query, stale check, render, detail, write. Each run leaves its temporary
 * directory behind.
 *
 * @return 0; -1 with a pending error on failure.
 */

int knowledge_bench_latency_bench(void)
{
	static const char *const keys[] = { "open", "query", "stale check", "render", "detail",
					    "write" };
	struct sp_map *rows = sp_map_new();
	size_t i;
	int run;

	for (i = 0; i < SP_ARRAY_LEN(keys); i++)
		sp_map_set(rows, keys[i], sp_vec_new());

	for (run = 0; run < 5; run++) {
		if (latency_round(rows) < 0)
			return -1;
	}

	printf("latency (120 records, 20 bound to a file; 5 runs; ms median / max):\n");

	for (i = 0; i < SP_ARRAY_LEN(keys); i++) {
		const struct sp_vec *values = static_cast<const struct sp_vec*>(sp_map_get(rows, keys[i]));

		printf("  %-12s %8.2f / %8.2f\n", keys[i], 1000 * median(values),
		       1000 * maximum(values));
	}

	return 0;
}

/**
 * @brief Entry point of the knowledge benches.
 *
 * Arguments: tokens [--tokenize URL], discovery --model URL
 * [--model-name NAME] [--chars N], or latency.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 2 on a usage error, 1 when the bench fails.
 */

int knowledge_bench_main(int argc, char **argv)
{
	struct sp_args *parser = sp_args_new(SP_TEMP(struct sp_args_parser_opt, {
		.description = "Benchmarks for workspace knowledge exposure." }));
	const char *what;
	sp_val *args;
	int status;

	sp_args_add(parser, "what", SP_TEMP(struct sp_args_opt, {
		.choices = sp_args_choices("tokens", "discovery", "latency", NULL) }));
	sp_args_add(parser, "--tokenize", NULL);
	sp_args_add(parser, "--model", NULL);
	sp_args_add(parser, "--model-name", SP_TEMP(struct sp_args_opt, { .dflt = spv_str("qwen4") }));
	sp_args_add(parser, "--chars",
		    SP_TEMP(struct sp_args_opt, {
					   .dflt = spv_int(WORKSPACE_KNOWLEDGE_SUMMARY_CHARS) , .type = &sp_args_type_int }));
	args = sp_args_parse_argv(parser, argc, argv);

	if (!args)
		return sp_args_exit_code();

	what = sp_args_get_str(args, "what");

	if (sp_streq(what, "tokens"))
		status = knowledge_bench_tokens_bench(sp_args_get_str(args, "tokenize"));
	else if (sp_streq(what, "discovery"))
		status = knowledge_bench_discovery_bench(
			sp_args_get_str(args, "model"), sp_args_get_str(args, "model_name"),
			sp_args_get_int(args, "chars", WORKSPACE_KNOWLEDGE_SUMMARY_CHARS));
	else
		status = knowledge_bench_latency_bench();

	fflush(stdout);

	if (status < 0) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}
