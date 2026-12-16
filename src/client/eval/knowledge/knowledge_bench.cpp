/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
static Vec *fact_table;
static Vec *case_table;

/**
 * @brief Fills the shared tables of facts and cases.
 */

static void build_tables(void)
{
	size_t i;

	fact_table = Vec::create();
	case_table = Vec::create();

	for (i = 0; i < SP_ARRAY_LEN(::facts); i++)
		fact_table->push((void *)&::facts[i]);

	for (i = 0; i < SP_ARRAY_LEN(::cases); i++)
		case_table->push((void *)&::cases[i]);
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

static double median(const Vec *values)
{
	Vec *sorted = values->copy();
	size_t n = sorted->len;

	sorted->sort(compare_seconds, NULL);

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

static double maximum(const Vec *values)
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
 * @param rows     Key -> series (Vec * of double *).
 * @param key      The key.
 * @param seconds  The duration.
 */

static void record(Map *rows, const char *key, double seconds)
{
	double *slot = SP_NEW(double);

	*slot = seconds;
	(static_cast<Vec*>(rows->get(key)))->push(slot);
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
	HttpResp *response = sp_http_post_json(url, body, NULL, timeout);

	if (!response || sp_http_raise_for_status(response) < 0)
		return NULL;

	return response->json();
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

const char *KnowledgeBench::here(void)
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

const Vec *KnowledgeBench::facts(void)
{
	pthread_once(&once, build_tables);

	return fact_table;
}

/**
 * @brief Gives the labelled discovery cases, one per fact.
 *
 * @return The shared table (struct knowledge_bench_case *); not to be modified.
 */

const Vec *KnowledgeBench::cases(void)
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
 * @return The records as stored (Record *), in order; NULL with a
 *         pending error on failure.
 * @exception KnowledgeError when the store refuses a record.
 */

Vec *KnowledgeBench::records(KnowledgeStore *store, const char *workspace,
				       int64_t size)
{
	Vec *found = Vec::create();
	int64_t index;

	for (index = 0; index < size; index++) {
		Record *item;
		const char *subject, *statement;
		enum kind kind;

		if (index < (int64_t)SP_ARRAY_LEN(::facts)) {
			kind = ::facts[index].kind;
			subject = ::facts[index].subject;
			statement = ::facts[index].statement;
		} else {
			kind = KIND_PROJECT_FACT;
			subject = sp_fmt("module m%03lld", (long long)index);
			statement = sp_fmt("Module m%03lld is maintained by team %lld and lives in "
					   "src/modules/m%03lld/.",
					   (long long)index, (long long)(index % 7), (long long)index);
		}

		item = store->add(workspace, kind, subject, statement,
					   PROVENANCE_USER_CONFIRMED, NULL);

		if (!item)
			return NULL;

		found->push(item);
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

knowledge_bench_count_fn KnowledgeBench::counter(const char *url, void **ctx)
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
 * @param url  As KnowledgeBench::counter().
 * @return 0; -1 with a pending error on failure.
 */

int KnowledgeBench::tokens_bench(const char *url)
{
	static const int64_t sizes[] = { 5, 10, 25, 50, 100 };
	void *ctx;
	knowledge_bench_count_fn count = KnowledgeBench::counter(url, &ctx);
	size_t s, i;

	printf("tokens (%s):\n", sp_empty(url) ? "estimate, chars/3" : "model tokenizer");
	printf("  records  mode     all-in-full  selection  +1-shown  saving\n");

	for (s = 0; s < SP_ARRAY_LEN(sizes); s++) {
		KnowledgeStore *store = KnowledgeStore::create(":memory:", NULL, false, NULL,
								    NULL);
		Buf *all = Buf::create();
		Selection *selection;
		Vec *listed, *history;
		Record *first;
		int64_t everything, shown, one;

		if (!store)
			return -1;

		listed = KnowledgeBench::records(store, "bench", sizes[s]);

		if (!listed)
			return -1;

		all->add(WORKSPACE_KNOWLEDGE_HEADER);

		for (i = 0; i < listed->len; i++) {
			all->add(workspace_knowledge_full(static_cast<const Record*>(listed->items[i])));
			all->add("\n");
		}

		everything = count(ctx, all->str());

		if (everything < 0)
			return -1;

		selection = workspace_knowledge_select(listed, "");

		if (!selection)
			return -1;

		shown = count(ctx, selection->text);

		if (shown < 0)
			return -1;

		first = static_cast<Record*>(listed->items[0]);
		history = store->history("bench", first->record_id);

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
		store->close();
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

char *KnowledgeBench::ask(const char *url, const char *name, const char *system,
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

int KnowledgeBench::discovery_bench(const char *url, const char *name, int64_t chars)
{
	static const int64_t sizes[] = { 10, 25, 50, 100 };
	size_t s, i, j;

	printf("discovery (which record would be shown in full first; index lines carry "
	       "%lld characters of the statement):\n",
	       (long long)chars);

	for (s = 0; s < SP_ARRAY_LEN(sizes); s++) {
		KnowledgeStore *store = KnowledgeStore::create(":memory:", NULL, false, NULL,
								    NULL);
		Strv *mistakes = Strv::create();
		Vec *listed;
		int64_t right = 0;
		char *text;

		if (!store)
			return -1;

		listed = KnowledgeBench::records(store, "bench", sizes[s]);

		if (!listed)
			return -1;

		/*
		 * Forced to the index, whatever the size: what is measured is
		 * whether the index alone leads to the right record.
		 */

		text = sp_cat(WORKSPACE_KNOWLEDGE_HEADER, "Records, by id:\n",
			      workspace_knowledge_index(listed, chars), NULL);

		for (i = 0; i < SP_ARRAY_LEN(::cases); i++) {
			const Record *target = static_cast<const Record*>(listed->items[::cases[i].target]);
			Strv *found;
			const char *chosen, *picked;
			char *answer;

			answer = KnowledgeBench::ask(
				url, name,
				sp_cat("You are a coding agent working in a software project.", text,
				       NULL),
				sp_cat(::cases[i].question,
				       "\n\nWhich record id would you read in full to answer this? "
				       "Reply with the id only.",
				       NULL));

			if (!answer)
				return -1;

			found = Re::findall_p("k-[0-9a-f]{12}", 0, answer);
			chosen = found && found->len ? found->items[0]
						     : sp_cpslice(sp_strip(answer), 0, 20);

			if (sp_streq(chosen, target->record_id)) {
				right++;
				continue;
			}

			picked = chosen;

			for (j = 0; j < listed->len; j++) {
				const Record *r = static_cast<const Record*>(listed->items[j]);

				if (sp_streq(r->record_id, chosen)) {
					picked = r->subject;
					break;
				}
			}

			mistakes->push(sp_fmt("%s: chose %s, expected %s",
						      sp_repr(sp_cpslice(::cases[i].question, 0, 55)),
						      sp_repr(picked), sp_repr(target->subject)));
		}

		printf("  %3lld records: %lld/%zu correct\n", (long long)sizes[s], (long long)right,
		       SP_ARRAY_LEN(::cases));

		for (i = 0; i < mistakes->len; i++)
			printf("      %s\n", mistakes->items[i]);

		store->close();
	}

	return 0;
}

/**
 * @brief Runs one round of the latency bench, in a directory it removes.
 *
 * @param rows  Key -> series of durations, extended by this round.
 * @return 0; -1 with a pending error on failure.
 */

static int latency_round(Map *rows)
{
	static const enum lifecycle active_only[] = { LIFECYCLE_ACTIVE };
	KnowledgeStore *store;
	SourceRef *source;
	Vec *listed, *active, *history, *sources = Vec::create();
	Record *item;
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

	store = KnowledgeStore::create(path, NULL, false, NULL, NULL);

	if (!store)
		return -1;

	listed = KnowledgeBench::records(store, "bench", 100);

	if (!listed)
		return -1;

	source = workspace_knowledge_source_evidence(directory, "Makefile", "all: firmware.elf",
						     NULL, &why);
	sources->push(source);

	for (index = 0; index < 20; index++) {
		if (!store->add("bench", KIND_BUILD_FACT,
					 sp_fmt("target %d", index),
					 sp_fmt("Target %d builds firmware.elf.", index),
					 PROVENANCE_PROJECT_SOURCE,
					 SP_TEMP(struct knowledge_store_add_opts, { .sources = sources })))
			return -1;
	}

	store->close();

	clock = sp_time_perf_counter();
	store = KnowledgeStore::create(path, NULL, false, NULL, NULL);
	record(rows, "open", sp_time_perf_counter() - clock);

	if (!store)
		return -1;

	clock = sp_time_perf_counter();
	active = store->list("bench", active_only, 1);
	record(rows, "query", sp_time_perf_counter() - clock);

	if (!active)
		return -1;

	clock = sp_time_perf_counter();

	if (!store->validate("bench", directory))
		return -1;

	record(rows, "stale check", sp_time_perf_counter() - clock);

	clock = sp_time_perf_counter();

	if (!workspace_knowledge_select(active, "who owns module m042?"))
		return -1;

	record(rows, "render", sp_time_perf_counter() - clock);

	clock = sp_time_perf_counter();
	item = store->get("bench",
				   ((Record *)listed->items[3])->record_id);

	if (!item && sp_err())
		return -1;

	history = store->history("bench",
					  ((Record *)listed->items[3])->record_id);

	if (!history || !workspace_knowledge_detail(item, history))
		return -1;

	record(rows, "detail", sp_time_perf_counter() - clock);

	clock = sp_time_perf_counter();

	if (!store->add("bench", KIND_DECISION, "bench", "A decision.",
				 PROVENANCE_USER_CONFIRMED, NULL))
		return -1;

	record(rows, "write", sp_time_perf_counter() - clock);
	store->close();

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

int KnowledgeBench::latency_bench(void)
{
	static const char *const keys[] = { "open", "query", "stale check", "render", "detail",
					    "write" };
	Map *rows = Map::create();
	size_t i;
	int run;

	for (i = 0; i < SP_ARRAY_LEN(keys); i++)
		rows->set(keys[i], Vec::create());

	for (run = 0; run < 5; run++) {
		if (latency_round(rows) < 0)
			return -1;
	}

	printf("latency (120 records, 20 bound to a file; 5 runs; ms median / max):\n");

	for (i = 0; i < SP_ARRAY_LEN(keys); i++) {
		const Vec *values = static_cast<const Vec*>(rows->get(keys[i]));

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

int KnowledgeBench::main(int argc, char **argv)
{
	Args *parser = Args::create(SP_TEMP(struct sp_args_parser_opt, {
		.description = "Benchmarks for workspace knowledge exposure." }));
	const char *what;
	sp_val *args;
	int status;

	parser->add("what", SP_TEMP(struct sp_args_opt, {
		.choices = Args::choices("tokens", "discovery", "latency", NULL) }));
	parser->add("--tokenize", NULL);
	parser->add("--model", NULL);
	parser->add("--model-name", SP_TEMP(struct sp_args_opt, { .dflt = spv_str("qwen4") }));
	parser->add("--chars",
		    SP_TEMP(struct sp_args_opt, {
					   .dflt = spv_int(WORKSPACE_KNOWLEDGE_SUMMARY_CHARS) , .type = &sp_args_type_int }));
	args = parser->parse_argv(argc, argv);

	if (!args)
		return Args::exit_code();

	what = Args::get_str(args, "what");

	if (sp_streq(what, "tokens"))
		status = KnowledgeBench::tokens_bench(Args::get_str(args, "tokenize"));
	else if (sp_streq(what, "discovery"))
		status = KnowledgeBench::discovery_bench(
			Args::get_str(args, "model"), Args::get_str(args, "model_name"),
			Args::get_int(args, "chars", WORKSPACE_KNOWLEDGE_SUMMARY_CHARS));
	else
		status = KnowledgeBench::latency_bench();

	fflush(stdout);

	if (status < 0) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}
