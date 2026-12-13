/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the harness records at usage time, in the shape the trainers consume.
 *
 * A pure function of a recorded row: no model is asked anything, no file of
 * the tree is consulted, and a row that cannot be converted faithfully is
 * refused rather than guessed at. The verdict becomes the eligibility, and
 * "unrated" becomes incomplete rather than failed: work that nothing judged
 * is unmeasured, not wrong.
 */

#include <client/training/trajectory_episodes.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>

SP_EXC_DEFINE(TrajectoryConversionError, RuntimeError);

/**
 * @brief Gives what a recorded verdict licenses.
 *
 * @param verdict      "pass", "fail" or "unrated".
 * @param eligibility  Receives the eligibility.
 * @return False when the verdict is not a recorded one.
 */

bool trajectory_episodes_eligibility_by_verdict(const char *verdict,
						enum training_eligibility *eligibility)
{
	if (sp_streq(verdict, "pass")) {
		*eligibility = TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE;

		return true;
	}

	if (sp_streq(verdict, "fail")) {
		*eligibility = TRAINING_ELIGIBILITY_FAILURE_TRAJECTORY;

		return true;
	}

	if (sp_streq(verdict, "unrated")) {
		*eligibility = TRAINING_ELIGIBILITY_INCOMPLETE;

		return true;
	}

	return false;
}

/**
 * @brief Builds a canonical text content block.
 *
 * @param text  The text.
 * @return {"type": "text", "text": text}.
 */

static sp_val *text_block(const char *text)
{
	return spv_dict_of("type", spv_str("text"), "text", spv_str(text), NULL);
}

/**
 * @brief Serialises a value in the canonical form the hashes are taken over.
 *
 * @param value  Any JSON-like value.
 * @return Compact JSON with sorted keys, non-ASCII characters as they are.
 */

static char *canonical_bytes(const sp_val *value)
{
	return sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_SORT_KEYS | SP_JSON_COMPACT, -1);
}

/**
 * @brief The tool-view digest, byte for byte what the SFT builder recomputes.
 *
 * The builder re-hashes every snapshot and refuses the episode when a key
 * does not match its value. Kept here rather than shared so the recorder
 * does not depend on the exporter, but it must not drift from it.
 *
 * @param value  Any JSON-like value.
 * @return The SHA-256 digest, as 64 lowercase hex digits.
 */

static char *hash_value(const sp_val *value)
{
	return sp_sha256_hex(canonical_bytes(value));
}

/**
 * @brief Gives a short digest of a value.
 *
 * @param value  Any JSON-like value.
 * @return The first 16 hex digits of its hash.
 */

static char *short_hash(const sp_val *value)
{
	return sp_slice(hash_value(value), 0, 16);
}

/**
 * @brief Snapshots the tools a row could see, and hashes the snapshot.
 *
 * A recorded row names the tools it called and nothing more: descriptions
 * and argument schemas belong to the harness version, not to the turn. A
 * caller holding the registry passes them and the snapshot is faithful;
 * without them the names still carry, with empty schemas that validate
 * vacuously rather than falsely.
 *
 * @param names     The tool names, repeats allowed.
 * @param schemas   Dict: tool name -> {"description", "input_schema"}; may be NULL.
 * @param snapshot  Receives {"tools": [...]}, one entry per distinct name, sorted.
 * @return The digest of the snapshot.
 */

static char *tool_view(const struct sp_strv *names, const sp_val *schemas, sp_val **snapshot)
{
	struct sp_strv *distinct = sp_strv_sorted(sp_strv_unique(names));
	sp_val *tools = spv_list();
	size_t i;

	for (i = 0; i < distinct->len; i++) {
		const char *name = distinct->items[i];
		sp_val *entry = spv_get(spv_truthy(schemas) ? schemas : NULL, name);
		sp_val *description;
		sp_val *input_schema;

		if (!spv_truthy(entry))
			entry = NULL;

		description = spv_has(entry, "description") ? spv_get(entry, "description")
							    : spv_str("");
		input_schema = spv_has(entry, "input_schema") ? spv_get(entry, "input_schema")
							      : spv_dict();
		spv_append(tools, spv_dict_of(
				   "name", spv_str(name),
				   "description", spv_str(spv_is_str(description)
							  ? spv_as_str(description)
							  : spv_to_str(description)),
				   "input_schema", spv_is_dict(input_schema) ? spv_copy(input_schema)
									     : spv_dict(),
				   NULL));
	}

	*snapshot = spv_dict_of("tools", tools, NULL);

	return hash_value(*snapshot);
}

/**
 * @brief Gives the steps of a row after checking their shape.
 *
 * @param row  The recorded row, a dict.
 * @return The list of step dicts, empty when the row has none; NULL with a
 *         pending error.
 * @exception TrajectoryConversionError when the steps are not a list of
 *            dicts that each name a tool.
 */

static sp_val *row_steps(const sp_val *row)
{
	sp_val *steps = spv_get(row, "steps");
	sp_val *step;

	if (!steps)
		return spv_list();

	if (!spv_is_list(steps))
		return static_cast<sp_val*>(sp_raise(&TrajectoryConversionError, "trajectory steps must be an array"));

	SPV_LIST_FOREACH(steps, step) {
		if (!spv_is_dict(step) || !spv_truthy(spv_get(step, "tool")))
			return static_cast<sp_val*>(sp_raise(&TrajectoryConversionError,
					"a trajectory step must name a tool"));
	}

	return spv_copy(steps);
}

/**
 * @brief Gives the text of a value as the str() constructor does.
 *
 * @param v  The value.
 * @return The string itself, or the text form of any other value.
 */

static const char *text_of(const sp_val *v)
{
	return spv_is_str(v) ? spv_as_str(v) : spv_to_str(v);
}

/**
 * @brief Gives a stable identifier for a recorded row.
 *
 * It comes from the row's content, so converting the same file twice writes
 * the same episodes. The task id alone will not do: a session answers many
 * turns under one task.
 *
 * @param row    The recorded row, a dict.
 * @param index  Position of the row in its file.
 * @return The sanitised task id, at most 40 characters, a dash and 16 hex
 *         digits; NULL with a pending error.
 * @exception TrajectoryConversionError when the row's steps are not a list of
 *            dicts that each name a tool.
 * @exception AttributeError when row is not a dict.
 */

char *trajectory_episodes_episode_id_for(const sp_val *row, int64_t index)
{
	sp_val *task_value;
	const char *task;
	sp_val *steps;
	sp_val *action_ids = spv_list();
	sp_val *step;
	struct sp_buf *safe = sp_buf_new();
	const char *p;
	char *stamp;

	if (!spv_is_dict(row))
		return static_cast<char*>(sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
				spv_is_list(row) ? "list" : (spv_is_str(row) ? "str" : "object")));

	task_value = spv_get(row, "task_id");
	task = spv_truthy(task_value) ? text_of(task_value) : "turn";
	steps = row_steps(row);

	if (!steps)
		return NULL;

	SPV_LIST_FOREACH(steps, step) {
		spv_append(action_ids, spv_get(step, "action_id"));
	}

	stamp = short_hash(spv_list_of(4, spv_get(row, "question"), spv_get(row, "answer"),
				       action_ids, spv_int(index)));

	for (p = task; *p;) {
		const char *start = p;
		uint32_t cp = sp_utf8_next(&p);
		char *one = sp_strndup(start, (size_t)(p - start));

		if (cp == '-' || cp == '_' || sp_isalnum(one))
			sp_buf_add(safe, one);
		else
			sp_buf_addc(safe, '-');
	}

	return sp_fmt("%s-%s", sp_cpslice(sp_buf_str(safe), 0, 40), stamp);
}

/**
 * @brief Builds one turn of a converted row; the fields shared by every turn.
 *
 * @param episode_id  Identifier of the episode.
 * @param task_id     Identifier of the task.
 * @param session_id  Session identifier; NULL when none.
 * @param position    Index of the turn in the episode.
 * @param system      System prompt.
 * @param seen        The conversation as it stood before the turn; copied.
 * @param view_hash   Digest of the row's tool view.
 * @param names       Sorted distinct tool names of the row.
 * @return The turn.
 */

static struct training_turn *base_turn(const char *episode_id, const char *task_id,
				       const char *session_id, int64_t position,
				       const char *system, const sp_val *seen,
				       const char *view_hash, const struct sp_strv *names)
{
	struct training_turn *turn = training_turn_new();

	turn->turn_id = sp_fmt("%s-%lld", episode_id, (long long)position);
	turn->episode_id = episode_id;
	turn->task_id = task_id;
	turn->session_id = session_id;
	turn->turn_index = position;
	turn->role = "assistant";
	turn->system = system;
	turn->messages = spv_copy(seen);
	turn->tool_view_hash = view_hash;
	turn->tool_names = sp_strv_copy(names);

	return turn;
}

/**
 * @brief Gives a row field, or "" when it is absent or empty.
 *
 * @param row  The recorded row.
 * @param key  The field.
 * @return The value as recorded, or the empty string.
 */

static sp_val *field_or_empty(const sp_val *row, const char *key)
{
	sp_val *value = spv_get(row, key);

	return spv_truthy(value) ? value : spv_str("");
}

/**
 * @brief Converts one recorded turn to a canonical training episode.
 *
 * @param row   The recorded row.
 * @param opts  Optional arguments; NULL for the defaults.
 * @return The episode; NULL with a pending error.
 * @exception TrajectoryConversionError when row is not a dict, carries no
 *            question or answer, has malformed steps or an unknown verdict.
 */

struct training_episode *trajectory_episodes_episode_from_row(
	const sp_val *row, const struct trajectory_episodes_episode_from_row_opts *opts)
{
	struct trajectory_episodes_episode_from_row_opts defaults = { 0 };
	enum training_eligibility eligibility;
	struct training_episode *episode;
	struct training_turn *turn;
	struct sp_strv *names = sp_strv_new();
	struct sp_strv *sorted_names;
	const char *system;
	const char *question;
	const char *answer;
	const char *verdict;
	const char *episode_id;
	const char *task_id;
	const char *when;
	const char *verification;
	sp_val *verdict_value;
	sp_val *steps;
	sp_val *seen;
	sp_val *snapshot = NULL;
	sp_val *reasons;
	sp_val *step;
	char *view_hash;
	int64_t position = 0;

	if (!opts)
		opts = &defaults;

	system = opts->system ? opts->system : "";

	if (!spv_is_dict(row))
		return static_cast<struct training_episode*>(sp_raise(&TrajectoryConversionError, "a trajectory row must be an object"));

	question = spv_as_str(spv_get(row, "question"));
	answer = spv_as_str(spv_get(row, "answer"));

	if (!question || !sp_strip(question)[0])
		return static_cast<struct training_episode*>(sp_raise(&TrajectoryConversionError, "a trajectory row must carry a question"));

	if (!answer)
		return static_cast<struct training_episode*>(sp_raise(&TrajectoryConversionError, "a trajectory row must carry an answer"));

	verdict_value = spv_get(row, "verdict");
	verdict = spv_truthy(verdict_value) ? text_of(verdict_value) : "unrated";

	if (!trajectory_episodes_eligibility_by_verdict(verdict, &eligibility))
		return static_cast<struct training_episode*>(sp_raise(&TrajectoryConversionError, "unknown verdict: %s", sp_repr(verdict)));

	steps = row_steps(row);

	if (!steps)
		return NULL;

	episode_id = trajectory_episodes_episode_id_for(row, opts->index);

	if (!episode_id)
		return NULL;

	task_id = spv_truthy(spv_get(row, "task_id")) ? text_of(spv_get(row, "task_id"))
						       : episode_id;

	/*
	 * The turn's own time, never the ingestion's: stamping the current time
	 * would make the same row convert to different content each time, which
	 * the store rightly refuses as a conflicting episode. A row recorded
	 * before the recorder stamped anything carries no time, and says so.
	 */

	if (opts->timestamp && opts->timestamp[0])
		when = opts->timestamp;
	else if (spv_truthy(spv_get(row, "timestamp")))
		when = text_of(spv_get(row, "timestamp"));
	else
		when = "";

	/*
	 * The conversation as it grows: the messages of a turn are this list as
	 * it stood before that turn spoke, which is what the model actually saw.
	 */

	seen = spv_list_of(1, spv_dict_of("role", spv_str("user"),
					  "content", spv_list_of(1, text_block(question)), NULL));
	episode = training_episode_new();

	SPV_LIST_FOREACH(steps, step) {
		sp_strv_push(names, text_of(spv_get(step, "tool")));
	}

	/*
	 * One view for the whole row: the tools it could reach did not change
	 * between its calls, and the builder indexes turns into this table.
	 */

	view_hash = tool_view(names, opts->tool_schemas, &snapshot);
	sorted_names = sp_strv_sorted(sp_strv_unique(names));

	SPV_LIST_FOREACH(steps, step) {
		struct training_tool_call *call = training_tool_call_new();
		sp_val *action_id = spv_get(step, "action_id");
		sp_val *arguments = spv_get(step, "arguments");
		sp_val *result_value = spv_get(step, "result");
		const char *call_id;
		const char *name = text_of(spv_get(step, "tool"));
		const char *result;

		call_id = spv_truthy(action_id) ? text_of(action_id)
						: sp_fmt("call_%lld", (long long)position);
		arguments = spv_is_dict(arguments) ? spv_copy(arguments) : spv_dict();
		result = sp_cpslice(spv_truthy(result_value) ? text_of(result_value) : "", 0,
				    TRAJECTORY_EPISODES_RESULT_LIMIT);

		turn = base_turn(episode_id, task_id, opts->session_id, position, system, seen,
				 view_hash, sorted_names);
		turn->purpose = "tool_action";
		turn->primary_candidate = false;
		turn->tools_enabled = true;
		turn->assistant_output = "";
		turn->stop_reason = "tool_use";
		call->tool_call_id = call_id;
		call->name = name;
		call->arguments = arguments;
		call->action_id = action_id ? text_of(action_id) : NULL;
		call->status = spv_get(step, "status") ? text_of(spv_get(step, "status")) : NULL;
		call->model_content = result;
		call->result_reference = spv_get(step, "result_reference")
						 ? text_of(spv_get(step, "result_reference")) : NULL;
		call->provenance = training_provenance_str(TRAINING_PROVENANCE_TOOL_OUTPUT);
		sp_vec_push(turn->tool_calls, call);
		sp_vec_push(episode->turns, turn);

		spv_append(seen, spv_dict_of(
				   "role", spv_str("assistant"),
				   "content", spv_list_of(1, spv_dict_of(
							   "type", spv_str("tool_use"),
							   "id", spv_str(call_id),
							   "name", spv_str(name),
							   "arguments", arguments, NULL)),
				   NULL));
		spv_append(seen, spv_dict_of(
				   "role", spv_str("user"),
				   "content", spv_list_of(1, spv_dict_of(
							   "type", spv_str("tool_result"),
							   "tool_call_id", spv_str(call_id),
							   "content", spv_str(result), NULL)),
				   NULL));
		position++;
	}

	/*
	 * The turn that answered. It is the only primary candidate: the tool
	 * turns are how it got there, and the SFT builder selects one target.
	 */

	turn = base_turn(episode_id, task_id, opts->session_id, (int64_t)spv_len(steps), system,
			 seen, view_hash, sorted_names);
	turn->purpose = "final_response";
	turn->primary_candidate = true;
	turn->tools_enabled = names->len > 0;
	turn->assistant_output = answer;
	turn->stop_reason = "end_turn";
	sp_vec_push(episode->turns, turn);

	if (sp_streq(verdict, "pass")) {
		verification = "passed";
		reasons = spv_list();
	} else if (sp_streq(verdict, "fail")) {
		verification = "failed";
		reasons = spv_list_of(1, spv_str("project build or tests failed"));
	} else {
		verification = "unverified";
		reasons = spv_list_of(1, spv_str("nothing judged this turn"));
	}

	episode->schema_version = TRAINING_DATA_TRAINING_SCHEMA_VERSION;
	episode->episode_id = episode_id;
	episode->task_id = task_id;
	episode->session_id = opts->session_id;
	episode->timestamp = when;
	episode->provenance = spv_dict_of("origin", spv_str("NORMAL_USAGE"),
					  "recorder", spv_str("trajectories.jsonl"),
					  "source", field_or_empty(row, "source"),
					  "project", field_or_empty(row, "project"),
					  NULL);
	episode->task = spv_dict_of("objective", spv_str(question),
				    "project", field_or_empty(row, "project"),
				    "bench", field_or_empty(row, "bench"),
				    NULL);
	episode->tool_views = spv_dict_of(view_hash, snapshot, NULL);
	episode->execution = spv_dict_of("tool_calls", spv_int((int64_t)spv_len(steps)), NULL);
	episode->outcome = spv_dict_of("final_response", spv_str(answer),
				       "verdict", spv_str(verdict),
				       "terminal_task_status", spv_str("completed"),
				       "verification_status", spv_str(verification),
				       NULL);
	episode->training_metadata = spv_dict_of(
		"eligibility", spv_str(training_eligibility_str(eligibility)),
		"verdict", spv_str(verdict),
		"reasons", reasons,
		NULL);

	return episode;
}

/**
 * @brief Reads the lines of a trajectories file as text.
 *
 * Invalid UTF-8 is replaced, and "\r\n" and "\r" end a line as "\n" does.
 *
 * @param path  The file.
 * @return The lines, without their terminators; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

static struct sp_strv *file_lines(const char *path)
{
	char *text = sp_fs_read_text_ex(path, SP_DECODE_REPLACE, false);

	if (!text)
		return NULL;

	text = sp_replace(sp_replace(text, "\r\n", "\n"), "\r", "\n");

	return sp_split(text, "\n");
}

/**
 * @brief Reads every non-blank line of a trajectories file, in order.
 *
 * Rows rather than episodes, because the promotion policy's redaction has to
 * see a row before it is shaped. A malformed line is reported rather than
 * fatal: the file is appended to by a live session, and one bad line must
 * not cost the rest of the history. Invalid UTF-8 is replaced.
 *
 * @param path  The trajectories.jsonl file.
 * @return struct trajectory_episodes_rows_from_file_result *; NULL with a
 *         pending error.
 * @exception OSError when the file cannot be read.
 */

struct sp_vec *trajectory_episodes_rows_from_file(const char *path)
{
	struct sp_strv *lines = file_lines(path);
	struct sp_vec *out = sp_vec_new();
	size_t index;

	if (!lines)
		return NULL;

	for (index = 0; index < lines->len; index++) {
		struct trajectory_episodes_rows_from_file_result *item;
		const char *line = lines->items[index];
		sp_val *row;

		if (!sp_strip(line)[0])
			continue;

		item = SP_NEW(struct trajectory_episodes_rows_from_file_result);
		row = sp_json_loads(line);

		if (!row && sp_err()) {
			if (!sp_err_is(&ValueError))
				return NULL;

			item->error = sp_fmt("line %zu: %s", index + 1, sp_err_msg());
			sp_err_clear();
		} else {
			item->row = row;
		}

		sp_vec_push(out, item);
	}

	return out;
}

/**
 * @brief Converts every non-blank line of a trajectories file, in order.
 *
 * A line that does not parse or cannot be converted is reported rather than
 * fatal. Each row is converted with its zero-based line number as index.
 *
 * @param path          The trajectories.jsonl file.
 * @param system        System prompt of every turn; NULL for "".
 * @param session_id    NULL when none.
 * @param tool_schemas  Dict: tool name -> {"description", "input_schema"}; NULL for none.
 * @return struct trajectory_episodes_episodes_from_file_result *; NULL with a
 *         pending error.
 * @exception OSError when the file cannot be read.
 */

struct sp_vec *trajectory_episodes_episodes_from_file(const char *path, const char *system,
						      const char *session_id,
						      const sp_val *tool_schemas)
{
	struct sp_strv *lines = file_lines(path);
	struct sp_vec *out = sp_vec_new();
	size_t index;

	if (!lines)
		return NULL;

	for (index = 0; index < lines->len; index++) {
		struct trajectory_episodes_episodes_from_file_result *item;
		struct trajectory_episodes_episode_from_row_opts opts = { 0 };
		const char *line = lines->items[index];
		sp_val *row;

		if (!sp_strip(line)[0])
			continue;

		item = SP_NEW(struct trajectory_episodes_episodes_from_file_result);
		row = sp_json_loads(line);

		if (row || !sp_err()) {
			opts.system = system;
			opts.session_id = session_id;
			opts.index = (int64_t)index;
			opts.tool_schemas = tool_schemas;
			item->episode = trajectory_episodes_episode_from_row(row, &opts);
		}

		if (!item->episode) {
			if (!sp_err_is(&ValueError) && !sp_err_is(&TrajectoryConversionError))
				return NULL;

			item->error = sp_fmt("line %zu: %s", index + 1, sp_err_msg());
			sp_err_clear();
		}

		sp_vec_push(out, item);
	}

	return out;
}
