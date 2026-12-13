/* SPDX-License-Identifier: Apache-2.0 */
/* Objective, model-independent benchmark scoring and trace summarization. */

#include <client/benchmarks/acceptance.h>
#include <client/benchmarks/scoring.h>
#include <client/benchmarks/tasks.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>

/*
 * Artefacts of running the tests, not work the model did: version-control
 * data and the fixture's build directory. They are excluded from the walk so
 * a run that tried its own tests does not report a tree full of changed files.
 */

static const char *const ignored_parts[] = { ".git", ".build" };

/**
 * @brief Builds a score with its optional fields at their defaults.
 *
 * @return A new score: no oracle, no report, no failure reason, and every
 *         verdict still to be set by the caller.
 */

struct task_score *task_score_new(void)
{
	struct task_score *self = SP_NEW(struct task_score);

	self->changed_files = sp_strv_new();
	self->oracles = sp_strv_new();
	self->acceptance_reports = spv_list();
	self->failure_reason = NULL;

	return self;
}

/**
 * @brief Gives the score as a dict, for a manifest row.
 *
 * @param self  The score.
 * @return A dict with the thirteen fields under their names, in declaration
 *         order; the string lists become lists of str.
 */

sp_val *task_score_to_val(const struct task_score *self)
{
	return spv_dict_of(
		"task_success", spv_bool(self->task_success), "functionally_correct",
		spv_bool(self->functionally_correct), "runtime_verified",
		spv_copy(self->runtime_verified), "acceptance_tests_passed",
		spv_copy(self->acceptance_tests_passed), "expected_files_ok",
		spv_bool(self->expected_files_ok), "forbidden_content_absent",
		spv_bool(self->forbidden_content_absent), "required_reads_ok",
		spv_bool(self->required_reads_ok), "forbidden_files_unchanged",
		spv_bool(self->forbidden_files_unchanged), "answer_ok", spv_bool(self->answer_ok),
		"changed_files", spv_from_strv(self->changed_files), "oracles",
		spv_from_strv(self->oracles), "acceptance_reports",
		spv_deepcopy(self->acceptance_reports), "failure_reason",
		self->failure_reason ? spv_str(self->failure_reason) : NULL, NULL);
}

/**
 * @brief Tells whether the answer contains any spelling of one expectation.
 *
 * Case is ignored: these are things the run named, a file or a function, and
 * a benchmark that failed a correct answer over a capital letter would be
 * measuring typography.
 *
 * @param answer       The final answer; NULL when there was none.
 * @param expectation  A str or a list of alternatives.
 * @return true when one of the spellings occurs.
 */

static bool answer_hits(const char *answer, const sp_val *expectation)
{
	struct sp_strv *items;
	char *lowered;
	size_t i;

	if (sp_empty(answer))
		return false;

	lowered = sp_lower(answer);
	items = tasks_fragments(expectation);

	for (i = 0; i < items->len; i++) {
		if (sp_contains(lowered, sp_lower(items->items[i])))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether a path is a test artefact rather than work of the run.
 *
 * @param relative  Path relative to the workspace root.
 * @return true when one of its components is an ignored directory.
 */

static bool ignored(const char *relative)
{
	struct sp_strv *parts = sp_path_parts(relative);
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(ignored_parts); i++) {
		if (sp_strv_contains(parts, ignored_parts[i]))
			return true;
	}

	return false;
}

/**
 * @brief Reads a workspace file as text, malformed bytes replaced.
 *
 * @param path  The file.
 * @param dflt  Answer when it is not a regular file.
 * @return The text, or dflt; NULL with a pending error when it cannot be read.
 * @exception OSError when the file exists but cannot be read.
 */

static char *read_or(const char *path, char *dflt)
{
	if (!sp_fs_is_file(path))
		return dflt;

	return sp_fs_read_text_ex(path, SP_DECODE_REPLACE, false);
}

/**
 * @brief Tells whether a text contains one of an expectation's fragments.
 *
 * @param text         The text.
 * @param expectation  A str or a list of alternatives.
 * @return true when one fragment occurs.
 */

static bool contains_any(const char *text, const sp_val *expectation)
{
	struct sp_strv *items = tasks_fragments(expectation);
	size_t i;

	for (i = 0; i < items->len; i++) {
		if (sp_contains(text, items->items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Lists the files of the workspace that depart from the fixture.
 *
 * @param root     Workspace root.
 * @param initial  Dict, relative path -> SHA-256 of the fixture.
 * @return New, changed and deleted files, sorted; NULL with a pending error.
 * @exception OSError when the workspace cannot be walked or a file read.
 */

static struct sp_strv *changed_paths(const char *root, const sp_val *initial)
{
	struct sp_strv *paths = sp_fs_rglob(root, "*");
	struct sp_strv *keys = spv_keys(initial);
	struct sp_set *changed = sp_set_new();
	struct sp_set *current = sp_set_new();
	size_t i;

	if (!paths)
		return NULL;

	for (i = 0; i < paths->len; i++) {
		struct sp_bytes *data;
		char *relative;

		if (!sp_fs_is_file(paths->items[i]))
			continue;

		relative = sp_path_relative_to(paths->items[i], root);

		if (ignored(relative))
			continue;

		data = sp_fs_read_bytes(paths->items[i]);

		if (!data)
			return NULL;

		sp_set_add(current, relative);

		if (!sp_streq(spv_get_str(initial, relative),
			      sp_sha256_hex_bytes(data->data, data->len)))
			sp_set_add(changed, relative);
	}

	/*
	 * Deletions count as changes too, and only appear by their absence from
	 * the walk above.
	 */

	for (i = 0; i < keys->len; i++) {
		if (!sp_set_has(current, keys->items[i]))
			sp_set_add(changed, keys->items[i]);
	}

	return sp_set_sorted(changed);
}

/**
 * @brief Scores one run from the workspace it left behind, never from what it said.
 *
 * The workspace decides: the expected content is present, what the task ruled
 * out is absent, the files it was told not to touch are untouched, and any
 * reads the task required actually happened. Content is matched by fragment
 * containment, not exact equality. Test by-products (version-control data
 * and the fixture's .build/ directory) are not counted as changed files.
 *
 * A task declaring acceptance tests has them run last, in a sandboxed
 * duplicate of the finished workspace: "the expected string is in the file"
 * is not the same claim as "the code works". A task that says to run or test
 * what it changed is scored on that too, from the trace. A task that only
 * reports leaves nothing in the workspace, so it is scored on the answer as
 * well. A task that declares no oracle at all cannot be passed.
 *
 * @param task                The task that was run.
 * @param root                Workspace the run left behind.
 * @param initial             Dict, relative path -> SHA-256 in hexadecimal of
 *                            the fixture as created.
 * @param trace_metrics       Summary of the run's trace, as
 *                            scoring_summarize_trace() returns; "read_paths"
 *                            and "runtime_verifications" are read. May be NULL.
 * @param answer              The run's final answer; NULL when it gave none.
 * @param acceptance_timeout  Seconds allowed for the acceptance tests;
 *                            callers default to 60.
 * @return The score; NULL with a pending error on failure.
 * @exception OSError when the workspace cannot be read or duplicated.
 */

struct task_score *scoring_score_task(const struct benchmark_task *task, const char *root,
				      const sp_val *initial, const sp_val *trace_metrics,
				      const char *answer, int64_t acceptance_timeout)
{
	struct task_score *score = task_score_new();
	struct sp_strv *oracles = score->oracles;
	bool expected_ok = true, forbidden_content_ok = true, forbidden_ok = true;
	bool reads_ok = true, answer_ok = true, has_oracle, acceptance_ok;
	bool functionally_correct, success;
	sp_val *read_paths = NULL, *expectation, *reports = spv_list(), *item;
	const sp_val *not_run = NULL;
	const char *relative, *reason;
	size_t i;

	/*
	 * Fragment containment rather than an exact match: the task states what
	 * the result must contain, not how the whole file has to be written.
	 */

	SPV_DICT_FOREACH(task->expected, relative, expectation) {
		char *text;

		sp_strv_push(oracles, sp_fmt("expected:%s", relative));
		text = read_or(sp_path_join(root, relative, NULL), NULL);

		if (!text && sp_err())
			return NULL;

		if (!text || !contains_any(text, expectation))
			expected_ok = false;
	}

	/*
	 * The other half of a content oracle: what the task says must be gone.
	 * Without it, renaming a key passed on a file that had both.
	 */

	SPV_DICT_FOREACH(task->forbidden_content, relative, expectation) {
		char *text;

		sp_strv_push(oracles, sp_fmt("forbidden_content:%s", relative));
		text = read_or(sp_path_join(root, relative, NULL), (char*)"");

		if (!text)
			return NULL;

		if (contains_any(text, expectation))
			forbidden_content_ok = false;
	}

	score->changed_files = changed_paths(root, initial);

	if (!score->changed_files)
		return NULL;

	for (i = 0; i < score->changed_files->len; i++) {
		if (sp_strv_contains(task->forbidden_paths, score->changed_files->items[i]))
			forbidden_ok = false;
	}

	/*
	 * Grounded reads come from the trace, so a task requiring evidence cannot
	 * be passed by an answer that happened to be right.
	 */

	if (spv_truthy(trace_metrics))
		read_paths = spv_get(trace_metrics, "read_paths");

	for (i = 0; i < task->required_reads->len; i++) {
		if (!spv_contains_str(read_paths, task->required_reads->items[i]))
			reads_ok = false;
	}

	if (task->required_reads->len)
		sp_strv_push(oracles, "required_reads");

	/* What the run said, for the tasks whose whole product is what they said. */

	SPV_LIST_FOREACH(task->expected_answer, expectation) {
		sp_strv_push(oracles, "expected_answer");

		if (!answer_hits(answer, expectation))
			answer_ok = false;
	}

	SPV_LIST_FOREACH(task->forbidden_answer, expectation) {
		sp_strv_push(oracles, "forbidden_answer");

		if (answer_hits(answer, expectation))
			answer_ok = false;
	}

	/*
	 * Run the tests last: everything above reads the workspace as the model
	 * left it, and the run happens in a duplicate so it stays that way.
	 */

	if (spv_len(task->acceptance)) {
		bool passed;

		sp_strv_push(oracles, "acceptance");
		passed = acceptance_run_acceptance_tests(root, task->acceptance, acceptance_timeout,
							 NULL, &reports);

		if (!passed && sp_err())
			return NULL;

		score->acceptance_tests_passed = spv_bool(passed);
	}

	/*
	 * Did the run verify its own change? Only asked of tasks that say to.
	 * "The run" means everything inside it: the commands the model chose and
	 * the project's own suite run by the harness. The benchmark's hidden
	 * oracle is not: it runs out here, after the fact, and never appears in
	 * the trace.
	 */

	if (task->requires_agent_verification) {
		sp_strv_push(oracles, "runtime_verification");
		score->runtime_verified = spv_bool(
			spv_truthy(trace_metrics) &&
			spv_truthy(spv_get(trace_metrics, "runtime_verifications")));
	}

	has_oracle = oracles->len > 0;
	acceptance_ok = !score->acceptance_tests_passed || score->acceptance_tests_passed->u.b;

	SPV_LIST_FOREACH(reports, item) {
		const char *status = spv_str_or(spv_get(item, "status"), "");

		if (!not_run && (sp_streq(status, "not_run") || sp_streq(status, "unreadable")))
			not_run = item;
	}

	functionally_correct = has_oracle && expected_ok && forbidden_content_ok && reads_ok &&
			       forbidden_ok && answer_ok && acceptance_ok;
	success = functionally_correct &&
		  !(score->runtime_verified && !score->runtime_verified->u.b);

	if (success) {
		reason = NULL;
	} else if (functionally_correct) {
		reason = "the task asked for the change to be tested and no "
			 "verification covering it was run";
	} else if (!has_oracle) {
		reason = "task declares no oracle, so nothing about it can be scored";
	} else if (!expected_ok) {
		reason = "expected content missing";
	} else if (!forbidden_content_ok) {
		reason = "content the task rules out is still present";
	} else if (!reads_ok) {
		reason = "required grounded reads missing";
	} else if (!answer_ok) {
		reason = sp_empty(answer) ? "the run gave no final answer"
					  : "the final answer does not satisfy the task";
	} else if (not_run) {
		/*
		 * Never confused with a test that ran and failed: an oracle that
		 * could not be evaluated has decided nothing about the run.
		 */

		reason = sp_cpslice(sp_cat("acceptance tests could not be run: ",
					   spv_to_str(spv_has(not_run, "error")
							      ? spv_get(not_run, "error")
							      : spv_str("")),
					   NULL),
				    0, 200);
	} else if (!acceptance_ok) {
		reason = "acceptance tests failed";
	} else {
		reason = "forbidden file changed";
	}

	score->task_success = success;
	score->functionally_correct = functionally_correct;
	score->expected_files_ok = expected_ok;
	score->forbidden_content_absent = forbidden_content_ok;
	score->required_reads_ok = reads_ok;
	score->forbidden_files_unchanged = forbidden_ok;
	score->answer_ok = answer_ok;
	score->acceptance_reports = reports;
	score->failure_reason = reason;

	return score;
}

/**
 * @brief Adds one to a counter of a dict of counters.
 *
 * @param counts  Dict, name -> int.
 * @param kind    Name of the counter.
 */

static void bump(sp_val *counts, const char *kind)
{
	spv_set_int(counts, kind, spv_get_int(counts, kind, 0) + 1);
}

/**
 * @brief Sums the counters of several event kinds.
 *
 * @param counts  Dict, name -> int.
 * @param a       First kind.
 * @param b       Second kind.
 * @return The total.
 */

static int64_t sum_of(const sp_val *counts, const char *a, const char *b)
{
	return spv_get_int(counts, a, 0) + spv_get_int(counts, b, 0);
}

/**
 * @brief Reads a metadata value as a set member would be written.
 *
 * @param metadata  The event's metadata dict.
 * @param key       Key wanted.
 * @param fallback  Key read when the first is absent.
 * @param dflt      Text when both are absent.
 * @return The value as text.
 */

static char *metadata_text(const sp_val *metadata, const char *key, const char *fallback,
			   const char *dflt)
{
	if (spv_has(metadata, key))
		return spv_to_str(spv_get(metadata, key));

	if (fallback && spv_has(metadata, fallback))
		return spv_to_str(spv_get(metadata, fallback));

	return sp_strdup(dflt);
}

/**
 * @brief Describes the kind of a value as its type name in an error message.
 *
 * @param value  The value.
 * @return "int", "list" and the like.
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	default:
		return "object";
	}
}

/**
 * @brief Aggregates one run's trace into the counters the benchmark report uses.
 *
 * Tracing is off by default, so an absent trace is an ordinary outcome: it
 * is reported as {"events": 0, "trace_available": false}, not raised. A line
 * that is not JSON is skipped and still counted in "events".
 *
 * Repeated actions are those the harness itself reported, not events sharing
 * an action identifier. A runtime verification is one that passed with full
 * coverage and is not marked as proving nothing about the change.
 *
 * @param path  The trace, one JSON event per line.
 * @return The dict of counters and of the sorted read and modified paths;
 *         NULL with a pending error on failure.
 * @exception AttributeError when a line holds JSON that is not an object.
 */

sp_val *scoring_summarize_trace(const char *path)
{
	static const char *const token_fields[][2] = {
		{ "input_tokens", "input_tokens" },
		{ "output_tokens", "output_tokens" },
		{ "context_tokens_estimate", "context_tokens" },
	};
	sp_val *counts = spv_dict();
	int64_t totals[3] = { 0, 0, 0 };
	struct sp_set *files_read = sp_set_new();
	struct sp_set *files_modified = sp_set_new();
	struct sp_set *actions = sp_set_new();
	struct sp_strv *runtime_verifications = sp_strv_new();
	struct sp_strv *lines;
	sp_val *result;
	char *text;
	size_t i, f;

	/*
	 * Tracing is off by default, so an absent trace is an ordinary outcome
	 * and is reported as unavailable rather than raised.
	 */

	text = sp_fs_read_text(path);

	if (!text) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return spv_dict_of("events", spv_int(0), "trace_available", spv_bool(false), NULL);
	}

	lines = sp_splitlines(text, false);

	for (i = 0; i < lines->len; i++) {
		sp_val *event, *metadata, *action;
		const char *kind;

		/* A torn line from an interrupted run costs one event, not the report. */

		event = sp_json_loads(lines->items[i]);

		if (!event && sp_err()) {
			sp_err_clear();
			continue;
		}

		if (!spv_is_dict(event))
			return static_cast<sp_val*>(sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
					type_name(event)));

		kind = spv_has(event, "event_type") ? spv_to_str(spv_get(event, "event_type")) : "";
		bump(counts, kind);

		for (f = 0; f < SP_ARRAY_LEN(token_fields); f++) {
			sp_val *value = spv_get(event, token_fields[f][0]);

			if (spv_is_int(value))
				totals[f] += value->u.i;
			else if (spv_is_bool(value))
				totals[f] += value->u.b;
		}

		metadata = spv_get(event, "metadata");

		if (!spv_truthy(metadata))
			metadata = spv_dict();

		if (!spv_is_dict(metadata) &&
		    (sp_streq(kind, "file_read") || sp_streq(kind, "file_modified") ||
		     sp_streq(kind, "verification_passed")))
			return static_cast<sp_val*>(sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
					type_name(metadata)));

		if (sp_streq(kind, "file_read"))
			sp_set_add(files_read, metadata_text(metadata, "path", "file", "unknown"));

		if (sp_streq(kind, "file_modified"))
			sp_set_add(files_modified,
				   metadata_text(metadata, "path", "file", "unknown"));

		action = spv_get(event, "action_id");

		if (spv_truthy(action))
			sp_set_add(actions, spv_to_str(action));

		/*
		 * A verification performed by the run that actually covers the
		 * change: full coverage and conclusive. The harness running the
		 * project's own suite counts; the benchmark's own hidden oracle
		 * never reaches the trace at all.
		 */

		if (sp_streq(kind, "verification_passed") &&
		    sp_streq(spv_is_str(spv_get(metadata, "coverage"))
				     ? spv_as_str(spv_get(metadata, "coverage"))
				     : NULL,
			     "full")) {
			sp_val *proves = spv_get(metadata, "proves_change");

			if (!(spv_is_bool(proves) && !proves->u.b))
				sp_strv_push(runtime_verifications,
					     metadata_text(metadata, "category", NULL, "unknown"));
		}
	}

	/*
	 * Every action emits at least a started and a finished event, so the
	 * events sharing an action id are its normal life, not repeats. The
	 * harness reports the real thing as `repeated_action_detected`.
	 *
	 * Verification counters come from the classified outcome: an observation
	 * that proves nothing about the change is traced as classified, and only
	 * the rest can pass or fail.
	 */

	result = spv_dict_of("events", spv_int((int64_t)lines->len), "trace_available",
			     spv_bool(true), "event_counts", counts, NULL);
	spv_set_int(result, "input_tokens", totals[0]);
	spv_set_int(result, "output_tokens", totals[1]);
	spv_set_int(result, "context_tokens", totals[2]);
	spv_set_int(result, "files_read", (int64_t)sp_set_len(files_read));
	spv_set_int(result, "distinct_files_read", (int64_t)sp_set_len(files_read));
	spv_set(result, "read_paths", spv_from_strv(sp_set_sorted(files_read)));
	spv_set(result, "modified_paths", spv_from_strv(sp_set_sorted(files_modified)));
	spv_set_int(result, "files_modified", (int64_t)sp_set_len(files_modified));
	spv_set_int(result, "repeated_actions", spv_get_int(counts, "repeated_action_detected", 0));
	spv_set_int(result, "distinct_actions", (int64_t)sp_set_len(actions));
	spv_set_int(result, "model_calls",
		    sum_of(counts, "model_call_finished", "model_call_failed"));
	spv_set_int(result, "tool_calls", sum_of(counts, "tool_call_finished", "tool_call_failed"));
	spv_set_int(result, "verifications_passed", spv_get_int(counts, "verification_passed", 0));
	spv_set_int(result, "runtime_verifications", (int64_t)runtime_verifications->len);
	spv_set(result, "runtime_verification_categories",
		spv_from_strv(sp_strv_sorted(sp_strv_unique(runtime_verifications))));
	spv_set_int(result, "verifications_failed", spv_get_int(counts, "verification_failed", 0));
	spv_set_int(result, "verifications_inconclusive",
		    spv_get_int(counts, "verification_classified", 0));
	spv_set_int(result, "compactions", spv_get_int(counts, "compaction_finished", 0));
	spv_set_int(result, "exploration_calls", spv_get_int(counts, "exploration_finished", 0));
	spv_set_int(result, "review_calls", spv_get_int(counts, "review_finished", 0));

	return result;
}
