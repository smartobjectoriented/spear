/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Command-line runner for real local-model trials and deterministic manifest
 * output.
 *
 * The --real path launches the normal chat program in an isolated fixture,
 * so it exercises the configured model back end and the security boundary;
 * --smoke only validates the fixture, manifest and report plumbing.
 */

#include <math.h>

#include <client/benchmarks/benchmarks.h>
#include <client/benchmarks/config.h>
#include <client/benchmarks/reporting.h>
#include <client/benchmarks/runner.h>
#include <client/benchmarks/scoring.h>
#include <client/benchmarks/tasks.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_time.h>

/* The help text's description: the module documentation. */

#define DESCRIPTION                                                                    \
	"CLI runner for real local-model trials and deterministic manifest output.\n" \
	"\n"                                                                           \
	"The ``--real`` path launches the normal ``spear-rag-chat`` CLI in an isolated\n" \
	"fixture.  It therefore exercises the configured ModelBackend and security\n"  \
	"boundary; it never imports a fake provider.  ``--smoke`` only validates\n"    \
	"fixture/manifest/report plumbing and is not a quality measurement.\n"

/**
 * @brief Reads a numeric environment variable as an integer.
 *
 * @param name  Variable.
 * @param dflt  Text used when it is unset.
 * @param out   Receives the value.
 * @return 0; -1 with a pending error when the text is not an integer.
 * @exception ValueError "invalid literal for int() with base 10: '<text>'".
 */

static int env_int(const char *name, const char *dflt, int64_t *out)
{
	const char *text = sp_env_get(name, dflt);

	if (!sp_parse_int(text, out))
		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(text));

	return 0;
}

/**
 * @brief Describes the model a campaign runs against, for the manifest.
 *
 * Read from SPEAR_API_BASE, SPEAR_MODEL_NAME, SPEAR_TEMP, SPEAR_MAX_TOKENS
 * and SPEAR_CTX, with the chat program's defaults. Credential-like variables
 * and the rest of the environment are deliberately left out.
 *
 * @return The description dict; NULL with a pending error on failure.
 * @exception ValueError when one of the numeric variables is not a number.
 */

sp_val *runner_model_config(void)
{
	const char *temp = sp_env_get("SPEAR_TEMP", "0.25");
	int64_t max_tokens, context;
	double temperature;

	/* Deliberately exclude credential-like variables and the full environment. */

	if (!sp_parse_float(temp, &temperature))
		return static_cast<sp_val*>(sp_raise(&ValueError, "could not convert string to float: %s",
				sp_repr(temp)));

	if (env_int("SPEAR_MAX_TOKENS", "8192", &max_tokens) < 0 ||
	    env_int("SPEAR_CTX", "32768", &context) < 0)
		return NULL;

	return spv_dict_of(
		"backend", spv_str("openai-compatible"), "api_base",
		spv_str(sp_env_get("SPEAR_API_BASE", "http://127.0.0.1:8080/v1")), "model",
		spv_str(sp_env_get("SPEAR_MODEL_NAME", "qwen4")), "temperature",
		spv_float(temperature), "top_p", spv_float(0.8), "top_k", spv_int(20),
		"max_output_tokens", spv_int(max_tokens), "context_limit", spv_int(context),
		"thinking_disabled", spv_bool(true), NULL);
}

/**
 * @brief Describes the host a campaign runs on, for the manifest.
 *
 * @return A dict with "host", "cpu_count", "platform" and "gpu"; the latter
 *         is what nvidia-smi reports within two seconds, "none reported" when
 *         it prints nothing and "unavailable" when it cannot be run.
 */

sp_val *runner_hardware_config(void)
{
	sp_val *result = spv_dict_of("host", spv_str(sp_os_hostname()), "cpu_count",
				     spv_int(sp_os_cpu_count()), "platform",
				     spv_str(sp_os_platform()), "gpu", spv_str("unknown"), NULL);
	char *out;

	out = sp_proc_check_output(
		sp_strv_of("nvidia-smi", "--query-gpu=name,memory.total,driver_version",
			   "--format=csv,noheader", NULL),
		SP_TEMP(struct sp_proc_opts, {
					.timeout = 2 , .stderr_mode = SP_PROC_DEVNULL, .text = true }));

	if (!out) {
		if (!sp_err_is(&OSError) && !sp_err_is(&SubprocessError))
			return NULL;

		sp_err_clear();
		spv_set_str(result, "gpu", "unavailable");

		return result;
	}

	out = sp_strip(out);
	spv_set_str(result, "gpu", sp_empty(out) ? "none reported" : out);

	return result;
}

/**
 * @brief Gives the run's final answer, as the child recorded it.
 *
 * NULL means the turn produced no answer at all, which is not the same as an
 * empty one and must not read as a wrong one.
 *
 * @param path  File the child wrote its answer to.
 * @return The answer, malformed bytes replaced; NULL when it cannot be read.
 */

static char *read_answer(const char *path)
{
	char *text = sp_fs_read_text_ex(path, SP_DECODE_REPLACE, false);

	if (!text)
		sp_err_clear();

	return text;
}

/**
 * @brief Gives the commit the current directory's checkout is at.
 *
 * Outside a repository, or without git, the commit is unknown rather than a
 * reason to lose the run.
 *
 * @return The full commit hash, or "unknown".
 */

char *runner_commit(void)
{
	char *out = sp_proc_check_output(sp_strv_of("git", "rev-parse", "HEAD", NULL),
					 SP_TEMP(struct sp_proc_opts, {
						.stderr_mode = SP_PROC_DEVNULL, .text = true }));

	if (!out) {
		sp_err_clear();

		return sp_strdup("unknown");
	}

	return sp_strip(out);
}

/**
 * @brief Launches the chat program on a fixture, as a benchmark run.
 *
 * @param task           The task.
 * @param configuration  The ablation.
 * @param root           The fixture.
 * @param env            Environment of the child, already holding the run's paths.
 * @param timeout        Seconds allowed.
 * @return NULL when the child exited cleanly, else why it did not; a pending
 *         error only for what is neither a start failure nor a timeout.
 */

static char *launch(const struct benchmark_task *task, const struct ablation_config *configuration,
		    const char *root, sp_val *env, int64_t timeout)
{
	struct sp_proc_result *process;
	struct sp_strv *command;
	const char *key;
	sp_val *value;

	/*
	 * Benchmark-only switches are explicit child-process inputs. They leave
	 * ordinary invocations unchanged and are consumed when the chat program
	 * constructs its task request.
	 */

	SPV_DICT_FOREACH(ablation_config_to_val(configuration), key, value) {
		if (!sp_streq(key, "name"))
			spv_set_str(env, sp_cat("SPEAR_BENCH_", sp_upper(key), NULL),
				    spv_truthy(value) ? "1" : "0");
	}

	/*
	 * Targeted long-context fixtures opt into a benchmark-only history
	 * prelude that exercises the existing compaction threshold.
	 */

	if (sp_strv_contains(task->tags, "compaction"))
		spv_set_str(env, "SPEAR_BENCH_CONTEXT_TURNS", "38");

	/*
	 * --single-root, always: without it the child declares every registered
	 * corpus as an additional writable root. A run may write to its fixture
	 * and nowhere else.
	 */

	command = sp_strv_of(sp_app_program("spear-rag-chat"), "--auto", "--here", "--single-root",
			     NULL);
	process = sp_proc_run(command, SP_TEMP(struct sp_proc_opts, {
					       .cwd = root,
					       .env = sp_env_to_envp(env),
					       .input = sp_cat(task->objective, "\nexit\n", NULL),
					       .timeout = (double)timeout,
					       .capture_output = true,
					       .text = true,
					       .raise_timeout = true,
				       }));

	if (!process) {
		char *failure;

		if (!sp_err_is(&OSError) && !sp_err_is(&TimeoutExpired))
			return NULL;

		failure = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
		sp_err_clear();

		return failure;
	}

	if (process->returncode != 0)
		return sp_fmt("process_exit:%d", process->returncode);

	return NULL;
}

/**
 * @brief Gives a path as a manifest value when it exists.
 *
 * @param path  The path.
 * @return Its text, or None.
 */

static sp_val *existing(const char *path)
{
	return sp_fs_exists(path) ? spv_str(path) : NULL;
}

/**
 * @brief Runs the fixture part of one repetition, in its temporary directory.
 *
 * @param task                The task.
 * @param configuration       The ablation.
 * @param root                Temporary fixture directory.
 * @param paths               Dict of the run's files: "trace", "memories" (or
 *                            None), "answer", "state", "db".
 * @param real                Whether to launch the chat program.
 * @param timeout             Seconds allowed for it.
 * @param acceptance_timeout  Seconds allowed for the acceptance tests.
 * @param failure             Receives why the child failed, or NULL.
 * @param trace               Receives the trace summary.
 * @return The score; NULL with a pending error on failure.
 */

static struct task_score *run_fixture(const struct benchmark_task *task,
				      const struct ablation_config *configuration,
				      const char *root, const sp_val *paths, bool real,
				      int64_t timeout, int64_t acceptance_timeout,
				      const char **failure, sp_val **trace)
{
	const char *trace_path = spv_get_str(paths, "trace");
	const char *memories_path = spv_get_str(paths, "memories");
	const char *answer_path = spv_get_str(paths, "answer");
	sp_val *initial, *env;

	*failure = NULL;
	initial = tasks_create_fixture(task, root);

	if (!initial)
		return NULL;

	if (real) {
		if (sp_fs_mkdir(spv_get_str(paths, "state"), 0777, true, true) < 0 ||
		    sp_fs_mkdir(spv_get_str(paths, "db"), 0777, true, true) < 0)
			return NULL;

		env = sp_environ();
		spv_set_str(env, "SPEAR_TRACE", "1");
		spv_set_str(env, "SPEAR_TRACE_FILE", trace_path);
		spv_set_str(env, "SPEAR_TRAINING_DATA_ORIGIN", "BENCHMARK");
		spv_set_str(env, "SPEAR_STATE_DIR", spv_get_str(paths, "state"));
		spv_set_str(env, "SPEAR_DB_PATH", spv_get_str(paths, "db"));
		spv_set_str(env, "SPEAR_BENCH_ANSWER_FILE", answer_path);

		/*
		 * The fixtures are small projects with no owner to ask how they
		 * are tested, so the harness is allowed to infer it here.
		 */

		spv_set_str(env, "SPEAR_INFER_TEST_COMMAND", "1");

		/*
		 * A memory task's memories live beside the trace, not in the
		 * fixture: inside the workspace the model would read the file and
		 * the task would measure a text search rather than memory selection.
		 */

		if (memories_path) {
			if (tasks_create_memory_fixture(task, memories_path) < 0)
				return NULL;

			spv_set_str(env, "SPEAR_MEMORIES_FILE", memories_path);
		}

		*failure = launch(task, configuration, root, env, timeout);

		if (!*failure && sp_err())
			return NULL;
	}

	*trace = scoring_summarize_trace(trace_path);

	if (!*trace)
		return NULL;

	return scoring_score_task(task, root, initial, *trace, read_answer(answer_path),
				  acceptance_timeout);
}

/**
 * @brief Runs one repetition of one task and gives its manifest row.
 *
 * The fixture is created in a temporary directory, removed afterwards. With
 * `real`, the chat program is run in it non-interactively, restricted to that
 * single root, with the objective on its standard input; its trace, its
 * final answer, the task's memories, everything it accumulates and the
 * campaign's vector database all live under `output`, never in the fixture
 * and never in the operator's own state. The ablation switches reach the
 * child as SPEAR_BENCH_* variables. A child that cannot be started, times
 * out or exits with a failure status is recorded in the row, not raised.
 *
 * Without `real`, nothing is launched and the untouched fixture is scored.
 *
 * @param task                The task.
 * @param configuration       The ablation to run it under.
 * @param output              Directory of the campaign.
 * @param repetition          Number of the repetition, from 1.
 * @param real                Whether to launch the model-backed chat program.
 * @param timeout             Seconds allowed for the child.
 * @param acceptance_timeout  Seconds allowed for the task's acceptance tests;
 *                            callers default to 60.
 * @return The row dict; NULL with a pending error on failure.
 * @exception OSError when the fixture or the campaign's files cannot be written.
 * @exception ValueError as runner_model_config().
 */

sp_val *runner_run_one(const struct benchmark_task *task,
		       const struct ablation_config *configuration, const char *output,
		       int64_t repetition, bool real, int64_t timeout,
		       int64_t acceptance_timeout)
{
	char *resolved = sp_path_resolve(output, false);
	char *run_id, *trace_path, *memories_path = NULL, *answer_path, *state_dir, *db_path;
	struct sp_err_state *pending;
	struct task_score *score;
	const char *failure;
	char *directory;
	sp_val *paths, *trace = NULL, *row, *model;
	double start;

	if (!resolved)
		return NULL;

	run_id = sp_fmt("%s-r%lld-%s", task->task_id, (long long)repetition,
			sp_slice(sp_uuid4_hex(), 0, 8));

	/*
	 * The child runs with its fixture as working directory: the run's files
	 * are resolved before it starts, and never live inside that fixture.
	 * Everything the child accumulates lands under the run's own state
	 * directory, never in the operator's.
	 */

	trace_path = sp_path_join(resolved, sp_cat(run_id, ".trace.jsonl", NULL), NULL);

	if (task->memories->len)
		memories_path = sp_path_join(resolved, sp_cat(run_id, ".memories.md", NULL), NULL);

	answer_path = sp_path_join(resolved, sp_cat(run_id, ".answer.txt", NULL), NULL);
	state_dir = sp_path_join(resolved, "state", run_id, NULL);
	db_path = runner_campaign_db(output);

	if (!db_path)
		return NULL;

	paths = spv_dict_of("trace", spv_str(trace_path), "memories",
			    memories_path ? spv_str(memories_path) : NULL, "answer",
			    spv_str(answer_path), "state", spv_str(state_dir), "db",
			    spv_str(db_path), NULL);
	start = sp_time_monotonic();
	directory = sp_fs_mkdtemp(sp_fmt("spear-bench-%s-", task->task_id), NULL, NULL);

	if (!directory)
		return NULL;

	score = run_fixture(task, configuration, directory, paths, real, timeout,
			    acceptance_timeout, &failure, &trace);
	pending = sp_err_fetch();
	sp_fs_rmtree(directory, true);
	sp_err_restore(pending);

	if (!score)
		return NULL;

	model = runner_model_config();

	if (!model)
		return NULL;

	/*
	 * Two verdicts, kept apart: the file can be right and the task still not
	 * done. `success` is the task, what a campaign is asked about, and
	 * `task_success` the same value under its proper name;
	 * `functionally_correct` is what the oracle saw.
	 */

	row = spv_dict_of("run_id", spv_str(run_id), "task_id", spv_str(task->task_id),
			  "task_class", spv_str(task->task_class), "repetition",
			  spv_int(repetition), "commit", spv_str(runner_commit()), "suite_version",
			  spv_str(BENCHMARKS_SUITE_VERSION), "fixture_version",
			  spv_str(tasks_fixture_version(task)), "configuration",
			  ablation_config_to_val(configuration), "model", model, NULL);
	spv_set_bool(row, "task_success", score->task_success && !failure);
	spv_set_bool(row, "success", score->task_success && !failure);
	spv_set_bool(row, "functionally_correct", score->functionally_correct);
	spv_set(row, "runtime_verified", spv_copy(score->runtime_verified));
	spv_set(row, "scores", task_score_to_val(score));
	spv_set(row, "usage", trace);
	spv_set_float(row, "duration_seconds",
		      round((sp_time_monotonic() - start) * 1000) / 1000);
	spv_set_str(row, "trace_reference", trace_path);
	spv_set(row, "failure_reason",
		failure ? spv_str(failure)
			: (score->failure_reason ? spv_str(score->failure_reason) : NULL));
	spv_set(row, "oracles", spv_from_strv(benchmark_task_oracles(task)));
	spv_set(row, "memories_reference", memories_path ? spv_str(memories_path) : NULL);
	spv_set(row, "answer_reference", existing(answer_path));
	spv_set(row, "state_reference", existing(state_dir));
	spv_set(row, "db_reference", existing(db_path));
	spv_set_bool(row, "real_model", real);
	spv_set(row, "hardware", runner_hardware_config());

	if (sp_err())
		return NULL;

	spv_set_str(row, "timestamp", sp_datetime_now_iso(true, NULL));

	return row;
}

/**
 * @brief Gives the campaign's own vector database directory.
 *
 * One database for the whole campaign, never the production one: each
 * fixture is a fresh directory, so every run indexes into a collection of
 * its own, and those must not pile up in the operator's index.
 *
 * @param output  Directory of the campaign.
 * @return vector_store_dir_in() of the output, made absolute.
 */

char *runner_campaign_db(const char *output)
{
	char *resolved = sp_path_resolve(output, false);

	if (!resolved)
		return NULL;

	return vector_store_dir_in(resolved);
}

/**
 * @brief Reads every row of a manifest.
 *
 * @param manifest  The JSON Lines file.
 * @return The list of rows, blank lines skipped; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when a line is not JSON.
 */

static sp_val *read_rows(const char *manifest)
{
	char *text = sp_fs_read_text(manifest);
	sp_val *rows = spv_list();
	struct sp_strv *lines;
	size_t i;

	if (!text)
		return NULL;

	lines = sp_splitlines(text, false);

	for (i = 0; i < lines->len; i++) {
		sp_val *row;

		if (sp_empty(sp_strip(lines->items[i])))
			continue;

		row = sp_json_loads(lines->items[i]);

		if (!row && sp_err())
			return NULL;

		spv_append(rows, row);
	}

	return rows;
}

/**
 * @brief Declares the runner's options.
 *
 * @return The parser.
 */

static struct sp_args *make_parser(void)
{
	struct sp_args *parser = sp_args_new(SP_TEMP(struct sp_args_parser_opt, {
		.description = DESCRIPTION }));
	sp_val *choices = spv_from_strv(sp_map_keys(config_configurations()));

	sp_args_add(parser, "--configuration --config",
		    SP_TEMP(struct sp_args_opt, { .dflt = spv_str("full"), .choices = choices }));
	sp_args_add(parser, "--task", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(), .dest = "tasks" }));
	sp_args_add(parser, "--repetitions",
		    SP_TEMP(struct sp_args_opt, {
			.dflt = spv_int(1), .type = &sp_args_type_int }));
	sp_args_add(parser, "--output", NULL);
	sp_args_add(parser, "--real", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE, .help = "run the normal local ModelBackend CLI" }));
	sp_args_add(parser, "--smoke", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "fixture/manifest smoke run; not a quality result" }));
	sp_args_add(parser, "--timeout",
		    SP_TEMP(struct sp_args_opt, {
			.dflt = spv_int(180), .type = &sp_args_type_int }));
	sp_args_add(parser, "--acceptance-timeout",
		    SP_TEMP(struct sp_args_opt, { .dflt = spv_int(60), .type = &sp_args_type_int,
					   .help = "seconds allowed for a task's acceptance tests" }));
	sp_args_add(parser, "--resume", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_STORE_TRUE }));
	sp_args_add(parser, "--report", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "aggregate an existing manifest in --output" }));

	return parser;
}

/**
 * @brief Runs a campaign, or aggregates an existing one, from parsed options.
 *
 * @param parser  The parser, for usage errors.
 * @param args    The parsed options.
 * @return 0; -1 with a pending error (SystemExit for a usage error).
 */

static int run(struct sp_args *parser, const sp_val *args)
{
	int64_t repetitions = sp_args_get_int(args, "repetitions", 1);
	int64_t timeout = sp_args_get_int(args, "timeout", 180);
	int64_t acceptance_timeout = sp_args_get_int(args, "acceptance_timeout", 60);
	const struct ablation_config *configuration;
	const struct sp_vec *tasks;
	struct sp_set *completed = sp_set_new();
	const char *output = sp_args_get_str(args, "output");
	char *manifest, *resolved, *db, *text, *now;
	sp_val *rows, *task_ids, *campaign, *model;
	bool real;
	size_t i;

	if (repetitions < 1) {
		sp_args_error(parser, "--repetitions must be positive");

		return -1;
	}

	/*
	 * The default output is a timestamped directory beside the audit trail,
	 * so successive runs never overwrite one another.
	 */

	if (sp_empty(output)) {
		now = sp_time_strftime("%Y%m%d-%H%M%S", sp_time_now(), true);

		if (!now)
			return -1;

		output = sp_path_join(sp_app_dir(), "audit", "benchmarks", now, NULL);
	}

	if (sp_fs_mkdir(output, 0777, true, true) < 0)
		return -1;

	manifest = sp_path_join(output, "manifest.jsonl", NULL);

	if (sp_args_get_bool(args, "report")) {
		rows = read_rows(manifest);

		if (!rows || reporting_write_report(rows, output, NULL, NULL) < 0)
			return -1;

		return 0;
	}

	real = sp_args_get_bool(args, "real");

	if (!real && !sp_args_get_bool(args, "smoke")) {
		sp_args_error(parser, "choose --real or --smoke; smoke output is not a model "
				      "measurement");

		return -1;
	}

	configuration = config_get_configuration(sp_args_get_str(args, "configuration"));

	if (!configuration)
		return -1;

	tasks = tasks_get_tasks(sp_args_get_strv(args, "tasks"));

	if (sp_args_get_bool(args, "resume") && sp_fs_exists(manifest)) {
		sp_val *row;

		rows = read_rows(manifest);

		if (!rows)
			return -1;

		SPV_LIST_FOREACH(rows, row) {
			if (!spv_is_dict(row))
				return SP_RAISE_INT(&AttributeError,
						    "object has no attribute 'get'");

			sp_set_add(completed, spv_to_str(spv_get(row, "run_id")));
		}
	}

	/* Opened for appending even when nothing is left to run, as a log is. */

	if (sp_fs_append_text(manifest, "") < 0)
		return -1;

	for (i = 0; i < tasks->len; i++) {
		const struct benchmark_task *task = static_cast<const struct benchmark_task*>(tasks->items[i]);
		int64_t repetition;

		for (repetition = 1; repetition <= repetitions; repetition++) {
			char *prefix = sp_fmt("%s-r%lld-", task->task_id, (long long)repetition);
			struct sp_strv *done = sp_set_items(completed);
			bool skip = false;
			sp_val *row;
			size_t j;

			for (j = 0; j < done->len && !skip; j++)
				skip = sp_startswith(done->items[j], prefix);

			if (skip)
				continue;

			if (sp_check_interrupt() < 0)
				return -1;

			row = runner_run_one(task, configuration, output, repetition, real, timeout,
					     acceptance_timeout);

			if (!row)
				return -1;

			/*
			 * Written per row, so an interrupted run keeps every result it
			 * already produced and can be resumed.
			 */

			text = sp_json_dumps_ex(row, SP_JSON_SORT_KEYS, -1);

			if (!text || sp_fs_append_text(manifest, sp_cat(text, "\n", NULL)) < 0)
				return -1;
		}
	}

	rows = read_rows(manifest);

	if (!rows || reporting_write_report(rows, output, NULL, NULL) < 0)
		return -1;

	/*
	 * The campaign's own description, written beside the manifest rather
	 * than only printed: which stores it used is part of reading its numbers
	 * later.
	 */

	resolved = sp_path_resolve(output, false);
	db = runner_campaign_db(output);
	model = runner_model_config();

	if (!resolved || !db || !model)
		return -1;

	task_ids = spv_list();

	for (i = 0; i < tasks->len; i++)
		spv_append(task_ids,
			   spv_str(((const struct benchmark_task *)tasks->items[i])->task_id));

	campaign = spv_dict_of("output", spv_str(resolved), "configuration",
			       spv_str(configuration->name), "tasks", task_ids, "repetitions",
			       spv_int(repetitions), "real_model", spv_bool(real),
			       "suite_version", spv_str(BENCHMARKS_SUITE_VERSION), "commit",
			       spv_str(runner_commit()), "vector_store", spv_str(db), "state_root",
			       spv_str(sp_path_join(resolved, "state", NULL)), "model", model,
			       "timestamp", spv_str(sp_datetime_now_iso(true, NULL)), NULL);
	text = sp_json_dumps_ex(campaign, SP_JSON_SORT_KEYS, 2);

	if (!text || sp_fs_write_text(sp_path_join(output, "campaign.json", NULL),
				      sp_cat(text, "\n", NULL)) < 0)
		return -1;

	printf("%s\n", text);
	fflush(stdout);

	return 0;
}

/**
 * @brief Entry point of the benchmark runner.
 *
 * Options: --configuration/--config NAME, --task ID (repeatable),
 * --repetitions N, --output DIR, --real, --smoke, --timeout SECONDS,
 * --acceptance-timeout SECONDS, --resume, --report. One of --real, --smoke
 * or --report is required. Rows are appended to manifest.jsonl in the output
 * directory, one at a time, so an interrupted campaign keeps its results
 * and can be resumed; the summaries and campaign.json are written at the end.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 2 on a usage error.
 */

int runner_main(int argc, char **argv)
{
	struct sp_args *parser = make_parser();
	sp_val *args = sp_args_parse_argv(parser, argc, argv);

	if (!args || run(parser, args) < 0) {
		if (sp_err_is(&SystemExit))
			return sp_args_exit_code();

		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}
