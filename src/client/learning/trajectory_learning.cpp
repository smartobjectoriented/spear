/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bounded, advisory memory of observed coding trajectories: counts what a
 * task did, stores it per workspace in a local sqlite database, and recalls
 * the episodes that resemble a new request as an advisory note.
 */

#include <client/learning/trajectory_learning.h>

#include <errno.h>

#include <client/agent/host.h>
#include <client/agent/integration/agent_context.h>
#include <client/completion/verdict.h>
#include <client/learning/causal_review.h>
#include <client/learning/strategy_learning.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_sql.h>

/**
 * @brief Gives the names of the counters an episode carries.
 *
 * @return The ten counter names, from "actions" to "model_calls".
 */

const struct sp_strv *trajectory_learning_counts(void)
{
	static struct sp_strv *counts;

	if (!counts)
		counts = sp_strv_of("actions", "terminal", "refused", "incomplete", "masked",
				    "actual_nonzero", "actual_zero", "mutations",
				    "relevant_verification", "model_calls", NULL);

	return counts;
}

/**
 * @brief Gives the stop reasons an episode may record.
 *
 * @return The set of reasons.
 */

const struct sp_set *trajectory_learning_reasons(void)
{
	static struct sp_set *reasons;

	if (!reasons)
		reasons =
			sp_set_of("completed", "refusal", "model_failure", "invalid_turn",
				  "round_budget_exhausted", "tool_budget_exhausted", "interrupted",
				  "runtime_failure", "stalled", "budget_exhausted", NULL);

	return reasons;
}

/**
 * @brief Gives the core verdicts an episode may record.
 *
 * @return The set "NO_CHANGE", "UNVERIFIED", "VERIFIED".
 */

const struct sp_set *trajectory_learning_verdicts(void)
{
	static struct sp_set *verdicts;

	if (!verdicts)
		verdicts = sp_set_of("NO_CHANGE", "UNVERIFIED", "VERIFIED", NULL);

	return verdicts;
}

/**
 * @brief Gives the task statuses an episode may record.
 *
 * @return The set of statuses.
 */

const struct sp_set *trajectory_learning_task_statuses(void)
{
	static struct sp_set *statuses;

	if (!statuses)
		statuses = sp_set_of("completed", "failed", "interrupted", "blocked",
				     "budget_exhausted", NULL);

	return statuses;
}

/**
 * @brief Gives the request words too common to identify a task.
 *
 * @return The set of stop words.
 */

const struct sp_set *trajectory_learning_stop(void)
{
	static struct sp_set *stop;

	if (!stop)
		stop = sp_set_from_strv(sp_split(
			"the and for from with that this then into when what where "
			"which would should could please task check run use not you your are was "
			"were has have had all can will does did only also now than its "
			"les des une dans pour avec sur est sont pas cette ces que qui aux "
			"par puis faire svp donc plus",
			NULL));

	return stop;
}

/**
 * @brief Gives the fragments that disqualify a script path from being remembered.
 *
 * @return The fragments, lower case.
 */

const struct sp_strv *trajectory_learning_sensitive(void)
{
	static struct sp_strv *sensitive;

	if (!sensitive)
		sensitive = sp_strv_of("secret", "credential", "token", "passwd", "password",
				       "private-key", "id_rsa", "id_ed25519", "auth-key", NULL);

	return sensitive;
}

/**
 * @brief Gives the SHA-256 of a text, in hex.
 *
 * @param value  Text.
 * @return 64 hex digits.
 */

static char *digest(const char *value)
{
	return sp_sha256_hex(value);
}

/**
 * @brief Gives the sorted digests of the request's distinctive words.
 *
 * Bounds work as well as stored size. Digests are not encryption: common
 * words can be guessed, so this is no anonymization.
 *
 * @param request  Text of the request; NULL reads as "".
 * @return At most TRAJECTORY_LEARNING_MAX_TOKENS digests, in order.
 */

static struct sp_strv *request_digests(const char *request)
{
	struct sp_strv *words = sp_re_findall_p("[a-z0-9]{3,80}", 0,
						sp_lower(sp_cpslice(request ? request : "", 0,
								    16384)));
	struct sp_set *digests = sp_set_new();
	size_t i;

	for (i = 0; words && i < words->len; i++) {
		if (!sp_set_has(trajectory_learning_stop(), words->items[i]))
			sp_set_add(digests, digest(words->items[i]));
	}

	return sp_strv_slice(sp_set_sorted(digests), 0, TRAJECTORY_LEARNING_MAX_TOKENS);
}

/**
 * @brief Tells whether a script path may be remembered.
 *
 * @param path  Path relative to the root.
 * @return true for a short ".sh" path of plain components, none of which
 *         names a secret.
 */

static bool safe_relative(const char *path)
{
	struct sp_strv *parts;
	size_t i, j;

	if (!path || sp_cplen(path) > 240 || !sp_endswith(path, ".sh"))
		return false;

	parts = sp_split(path, "/");

	if (parts->len < 1 || parts->len > 12)
		return false;

	for (i = 0; i < parts->len; i++) {
		char *lower = sp_lower(parts->items[i]);

		if (!sp_re_fullmatch_p(TRAJECTORY_LEARNING_PART, 0, parts->items[i]))
			return false;

		for (j = 0; j < trajectory_learning_sensitive()->len; j++) {
			if (sp_contains(lower, trajectory_learning_sensitive()->items[j]))
				return false;
		}
	}

	return true;
}

/**
 * @brief Tells whether a value is a string that fully matches a pattern.
 *
 * @param value    Value to test.
 * @param pattern  Pattern.
 * @return true on a full match of a string.
 */

static bool str_matches(const sp_val *value, const char *pattern)
{
	return spv_is_str(value) && sp_re_fullmatch_p(pattern, 0, spv_as_str(value)) != NULL;
}

/**
 * @brief Fingerprints a bounded regular file without following path links.
 *
 * This is the file at observation or recall time, not an execution
 * attestation. Directory-relative opens avoid following a swapped link. No
 * byte is kept or sent to the model.
 *
 * @param root      Project root.
 * @param relative  Script path relative to the root.
 * @return The SHA-256 of the file in hex; NULL when the path is not safe,
 *         cannot be read, is not a regular file, is too large or changed
 *         while it was read.
 */

static char *fingerprint(const char *root, const char *relative)
{
	static char block[65536];
	struct sp_strv *parts;
	struct sp_hash *hash;
	struct stat before, after;
	char *real, *result = NULL;
	int directory = -1, fd = -1;
	int64_t total = 0;
	size_t i;

	if (!safe_relative(relative))
		return NULL;

	real = sp_path_realpath(root);

	if (!real) {
		sp_err_clear();

		return NULL;
	}

	directory = open(real, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (directory < 0)
		return NULL;

	parts = sp_split(relative, "/");

	for (i = 0; i + 1 < parts->len; i++) {
		int child = openat(directory, parts->items[i],
				   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

		close(directory);
		directory = child;

		if (directory < 0)
			return NULL;
	}

	fd = openat(directory, parts->items[parts->len - 1],
		    O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0 || fstat(fd, &before) < 0 || !S_ISREG(before.st_mode) ||
	    before.st_size > TRAJECTORY_LEARNING_MAX_SCRIPT_BYTES)
		goto out;

	hash = sp_hash_new(SP_HASH_SHA256);

	for (;;) {
		int64_t want = TRAJECTORY_LEARNING_MAX_SCRIPT_BYTES + 1 - total;
		ssize_t got = read(fd, block, want < 65536 ? (size_t)want : sizeof(block));

		if (got < 0)
			goto out;

		if (!got)
			break;

		total += got;

		if (total > TRAJECTORY_LEARNING_MAX_SCRIPT_BYTES)
			goto out;

		sp_hash_update(hash, block, (size_t)got);
	}

	if (fstat(fd, &after) < 0 || total != before.st_size || before.st_size != after.st_size ||
	    before.st_mtim.tv_sec != after.st_mtim.tv_sec ||
	    before.st_mtim.tv_nsec != after.st_mtim.tv_nsec ||
	    before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
	    before.st_ctim.tv_nsec != after.st_ctim.tv_nsec)
		goto out;

	result = sp_hash_hexdigest(hash);
out:
	if (fd >= 0)
		close(fd);

	close(directory);

	return result;
}

/**
 * @brief Creates a collector for one task.
 *
 * @param root            Project root; stored resolved.
 * @param request         Text of the request.
 * @param strategy_trial  Trial observed alongside; NULL when there is none.
 * @return The collector.
 */

struct episode_collector *episode_collector_new(const char *root, const char *request,
						struct trial *strategy_trial)
{
	struct episode_collector *self = SP_NEW(struct episode_collector);
	size_t i;

	self->strategy_trial = strategy_trial;
	self->root = sp_path_realpath(root);

	if (!self->root) {
		sp_err_clear();
		self->root = sp_path_abspath(root);
	}

	self->tokens = request_digests(request);
	self->counts = spv_dict();

	for (i = 0; i < trajectory_learning_counts()->len; i++)
		spv_set_int(self->counts, trajectory_learning_counts()->items[i], 0);

	self->candidates = spv_dict();

	return self;
}

/**
 * @brief Adds to one counter.
 *
 * @param counts  Counter dict.
 * @param name    Counter name.
 * @param by      Amount added.
 */

static void bump(sp_val *counts, const char *name, int64_t by)
{
	spv_set_int(counts, name, spv_get_int(counts, name, 0) + by);
}

/**
 * @brief Tells whether a value is the boolean true itself.
 *
 * @param value  Value to test.
 * @return true only for a bool holding true.
 */

static bool is_true(const sp_val *value)
{
	return spv_is_bool(value) && value->u.b;
}

/**
 * @brief Records one call of the task.
 *
 * A script run directly from the root that changed nothing is remembered
 * with its fingerprint; no file content is kept.
 *
 * @param self               Collector.
 * @param item               Record of the call.
 * @param changed            Whether a change was observed.
 * @param verified           Whether the call is a relevant verification.
 * @param generation_before  Mutation generation before the call.
 * @param generation_after   Mutation generation after the call.
 * @return 0, or -1 with a pending error.
 */

int episode_collector_observe(struct episode_collector *self, const struct tool_record *item,
			      bool changed, bool verified, int64_t generation_before,
			      int64_t generation_after)
{
	sp_val *c = self->counts;
	const sp_val *meta;
	sp_val *code;
	bool mutated, terminal;
	const char *command, *relative;
	char *print;

	if (self->strategy_trial)
		trial_observe(self->strategy_trial, item, changed, generation_before,
			      generation_after);

	bump(c, "actions", 1);
	mutated = changed || generation_after != generation_before;
	bump(c, "mutations", mutated);
	terminal = sp_streq(item->name, "terminal");
	bump(c, "terminal", terminal);

	if (item->refused) {
		bump(c, "refused", 1);

		return 0;
	}

	if (!terminal) {
		bump(c, "relevant_verification", verified);

		return 0;
	}

	meta = item->metadata;
	code = item->exit_code;

	if (item->timed_out || !is_true(spv_get(meta, "causal_executed")) || !spv_is_int(code) ||
	    code->u.i < 0 || code->u.i > 255) {
		bump(c, "incomplete", 1);

		return 0;
	}

	if (causal_review_possibly_masked(item)) {
		bump(c, "masked", 1);

		return 0;
	}

	bump(c, code->u.i == 0 ? "actual_zero" : "actual_nonzero", 1);
	bump(c, "relevant_verification", verified && code->u.i == 0);
	command = item->command ? item->command : "";

	if (mutated || !is_true(spv_get(meta, "causal_at_root")) || !sp_startswith(command, "./"))
		return 0;

	relative = command + 2;

	if (!safe_relative(relative) ||
	    (!spv_has(self->candidates, relative) &&
	     spv_len(self->candidates) >= TRAJECTORY_LEARNING_MAX_CANDIDATES) ||
	    !item->call_id || !sp_re_fullmatch_p(TRAJECTORY_LEARNING_ID, 0, item->call_id))
		return 0;

	print = fingerprint(self->root, relative);

	if (print)
		spv_set(self->candidates, relative,
			spv_dict_of("path", spv_str(relative), "sha256", spv_str(print),
				    "exit_code", spv_int(code->u.i), "action_id",
				    spv_str(item->call_id), NULL));

	return 0;
}

/**
 * @brief Closes the collection and renders the episode.
 *
 * @param self         Collector.
 * @param task_id      Identifier of the task.
 * @param reason       Reason the run stopped.
 * @param verdict      Core verdict of the task.
 * @param model_calls  Completed model calls.
 * @param task_status  Final status; NULL derives it from the reason.
 * @return The episode dict; scripts are kept only for a completed task.
 */

sp_val *episode_collector_finish(const struct episode_collector *self, const char *task_id,
				 const char *reason, const char *verdict, int64_t model_calls,
				 const char *task_status)
{
	const char *status = task_status;
	sp_val *counts = spv_copy(self->counts);
	sp_val *candidates = spv_list();
	sp_val *episode;
	size_t i;

	if (sp_empty(status))
		status =
			sp_set_has(trajectory_learning_task_statuses(), reason) ? reason : "failed";

	spv_set_int(counts, "model_calls", model_calls);

	if (sp_streq(reason, status) && sp_streq(status, "completed")) {
		for (i = 0; i < self->candidates->u.dict->len; i++)
			spv_append(candidates, static_cast<sp_val*>(self->candidates->u.dict->entries[i].value));
	}

	episode = spv_dict_of("schema_version", spv_int(TRAJECTORY_LEARNING_SCHEMA_VERSION),
			      "task_id", spv_str(task_id), "token_digests",
			      spv_from_strv(self->tokens), "reason", spv_str(reason), "verdict",
			      spv_str(verdict), "task_status", spv_str(status), "counts", counts,
			      "candidates", candidates, NULL);

	if (self->strategy_trial)
		spv_set(episode, "strategy_trial",
			trial_finish(self->strategy_trial, status, reason));

	return episode;
}

/**
 * @brief Tells whether a value is a plain int within bounds.
 *
 * @param value  Value to test.
 * @param low    Smallest accepted value.
 * @param high   Largest accepted value.
 * @return true for an int, not a bool, in [low, high].
 */

static bool int_within(const sp_val *value, int64_t low, int64_t high)
{
	return spv_is_int(value) && value->u.i >= low && value->u.i <= high;
}

/**
 * @brief Tells whether a dict has exactly the given keys.
 *
 * @param d     Dict.
 * @param keys  Expected keys.
 * @return true when the key sets are equal.
 */

static bool has_exact_keys(const sp_val *d, const struct sp_strv *keys)
{
	return spv_is_dict(d) && sp_set_eq(sp_set_from_strv(spv_keys(d)), sp_set_from_strv(keys));
}

/**
 * @brief Validates an episode, even one read from disk.
 *
 * Only bounded, typed fields are ever rendered.
 *
 * @param episode  Episode value.
 * @return true when every field is of the expected kind and consistent.
 */

static bool valid(const sp_val *episode)
{
	static const char *const at_most_actions[] = { "terminal", "refused", "mutations",
						       "relevant_verification" };
	static const char *const terminal_parts[] = { "incomplete", "masked", "actual_zero",
						      "actual_nonzero" };
	struct sp_strv *fields;
	sp_val *task, *tokens, *c, *candidates, *reason, *verdict, *status, *item, *value;
	struct sp_set *seen = sp_set_new();
	int64_t terminal_sum = 0;
	size_t i;

	if (!spv_is_dict(episode) || !spv_is_int(spv_get(episode, "schema_version")) ||
	    spv_get(episode, "schema_version")->u.i != TRAJECTORY_LEARNING_SCHEMA_VERSION)
		return false;

	task = spv_get(episode, "task_id");
	tokens = spv_get(episode, "token_digests");
	c = spv_get(episode, "counts");
	candidates = spv_get(episode, "candidates");
	reason = spv_get(episode, "reason");
	verdict = spv_get(episode, "verdict");
	status = spv_get(episode, "task_status");

	if (!str_matches(task, TRAJECTORY_LEARNING_ID) || !spv_is_str(reason) ||
	    !sp_set_has(trajectory_learning_reasons(), spv_as_str(reason)) ||
	    !spv_is_str(verdict) ||
	    !sp_set_has(trajectory_learning_verdicts(), spv_as_str(verdict)) ||
	    !spv_is_str(status) ||
	    !sp_set_has(trajectory_learning_task_statuses(), spv_as_str(status)) ||
	    !spv_is_list(tokens) || spv_len(tokens) > TRAJECTORY_LEARNING_MAX_TOKENS)
		return false;

	SPV_LIST_FOREACH(tokens, item) {
		if (!str_matches(item, TRAJECTORY_LEARNING_HEX))
			return false;

		sp_set_add(seen, spv_as_str(item));
	}

	if (sp_set_len(seen) != spv_len(tokens) || !has_exact_keys(c, trajectory_learning_counts()))
		return false;

	for (i = 0; i < c->u.dict->len; i++) {
		value = static_cast<sp_val*>(c->u.dict->entries[i].value);

		if (!int_within(value, 0, 10000000))
			return false;
	}

	for (i = 0; i < SP_ARRAY_LEN(at_most_actions); i++) {
		if (spv_get_int(c, at_most_actions[i], 0) > spv_get_int(c, "actions", 0))
			return false;
	}

	for (i = 0; i < SP_ARRAY_LEN(terminal_parts); i++)
		terminal_sum += spv_get_int(c, terminal_parts[i], 0);

	if (terminal_sum > spv_get_int(c, "terminal", 0) || !spv_is_list(candidates) ||
	    spv_len(candidates) > TRAJECTORY_LEARNING_MAX_CANDIDATES ||
	    ((!sp_streq(spv_as_str(reason), "completed") ||
	      !sp_streq(spv_as_str(status), "completed")) &&
	     spv_len(candidates)))
		return false;

	SPV_LIST_FOREACH(candidates, item) {
		sp_val *path;

		if (!has_exact_keys(item, sp_strv_of("path", "sha256", "exit_code", "action_id",
						     NULL)))
			return false;

		path = spv_get(item, "path");

		if (!spv_is_str(path) || !safe_relative(spv_as_str(path)) ||
		    !str_matches(spv_get(item, "sha256"), TRAJECTORY_LEARNING_HEX) ||
		    !int_within(spv_get(item, "exit_code"), 0, 255) ||
		    !str_matches(spv_get(item, "action_id"), TRAJECTORY_LEARNING_ID))
			return false;
	}

	fields = sp_strv_of("schema_version", "task_id", "token_digests", "reason", "verdict",
			    "task_status", "counts", "candidates", NULL);

	if (spv_has(episode, "strategy_trial")) {
		sp_strv_push(fields, "strategy_trial");

		return has_exact_keys(episode, fields) &&
		       strategy_learning_valid_trial(spv_get(episode, "strategy_trial"), episode);
	}

	return has_exact_keys(episode, fields);
}

/**
 * @brief Creates a store.
 *
 * @param db_path  Database file; stored absolute.
 * @return The store.
 */

struct episode_store *episode_store_new(const char *db_path)
{
	struct episode_store *self = SP_NEW(struct episode_store);

	self->db_path = sp_path_abspath(db_path);

	return self;
}

/**
 * @brief Opens the database, creating the file private and the schema.
 *
 * @param self  Store.
 * @return The connection; NULL with a pending error.
 */

static struct sp_sql *store_open(struct episode_store *self)
{
	struct sp_sql_opts opts = SP_SQL_OPTS_INIT;
	struct sp_sql *db;
	int fd;

	if (sp_fs_makedirs(sp_path_dirname(self->db_path), 0777, true) < 0)
		return NULL;

	fd = open(self->db_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);

	if (fd >= 0)
		close(fd);
	else if (errno != EEXIST)
		return static_cast<struct sp_sql*>(sp_raise_errno(errno, self->db_path));

	opts.timeout = 1.0;
	db = sp_sql_connect(self->db_path, &opts);

	if (!db)
		return NULL;

	if (!sp_sql_execute(db,
			    "CREATE TABLE IF NOT EXISTS episodes (\n"
			    "                seq INTEGER PRIMARY KEY, workspace TEXT NOT NULL,\n"
			    "                task TEXT NOT NULL, body TEXT NOT NULL, "
			    "UNIQUE(workspace, task))",
			    NULL) ||
	    !sp_sql_execute(
		    db, "CREATE INDEX IF NOT EXISTS episodes_workspace ON episodes(workspace, seq)",
		    NULL)) {
		struct sp_err_state *state = sp_err_fetch();

		sp_sql_close(db);
		sp_err_restore(state);

		return NULL;
	}

	return db;
}

/**
 * @brief Ends the transaction of a block and closes the connection.
 *
 * Commits when no error is pending, else rolls back; a pending error stays.
 *
 * @param db  Connection.
 * @return 0 when committed; -1 with a pending error.
 */

static int store_close(struct sp_sql *db)
{
	struct sp_err_state *state;
	int rc = sp_sql_with_exit(db);

	state = sp_err_fetch();
	sp_sql_close(db);
	sp_err_restore(state);

	return rc;
}

/**
 * @brief Identifies a workspace by the digest of its resolved root.
 *
 * @param root  Project root.
 * @return The digest; NULL with a pending error.
 */

static char *workspace_of(const char *root)
{
	char *real = sp_path_realpath(root);

	return real ? digest(real) : NULL;
}

/**
 * @brief Stores an episode once per workspace and task, and prunes old ones.
 *
 * @param self     Store.
 * @param root     Project root identifying the workspace.
 * @param episode  Episode dict from episode_collector_finish().
 * @return true when the episode was stored; false when it is invalid or
 *         already recorded, and with a pending error when the database fails.
 * @exception OSError when the database file cannot be created.
 * @exception SqliteError when the database fails.
 */

bool episode_store_record(struct episode_store *self, const char *root, const sp_val *episode)
{
	struct sp_sql_cursor *cursor;
	struct sp_sql *db;
	char *workspace;
	bool inserted = false;

	if (!valid(episode))
		return false;

	workspace = workspace_of(root);

	if (!workspace)
		return false;

	db = store_open(self);

	if (!db)
		return false;

	cursor = sp_sql_execute(
		db, "INSERT OR IGNORE INTO episodes(workspace,task,body) VALUES(?,?,?)",
		spv_list_of(3, spv_str(workspace), spv_get(episode, "task_id"),
			    spv_str(sp_json_dumps_ex(episode, SP_JSON_COMPACT, -1))));

	if (cursor && sp_sql_rowcount(cursor) > 0) {
		inserted = true;
		sp_sql_execute(db,
			       "DELETE FROM episodes WHERE workspace=? AND seq NOT IN\n"
			       "                (SELECT seq FROM episodes WHERE workspace=? "
			       "ORDER BY seq DESC LIMIT ?)",
			       spv_list_of(3, spv_str(workspace), spv_str(workspace),
					   spv_int(TRAJECTORY_LEARNING_MAX_EPISODES)));
	}

	if (store_close(db) < 0)
		return false;

	return inserted;
}

/**
 * @brief Reads the validated recent episodes of the exact workspace.
 *
 * @param self   Store.
 * @param root   Project root identifying the workspace.
 * @param limit  Most episodes to read, clamped to 1..TRAJECTORY_LEARNING_MAX_EPISODES;
 *               TRAJECTORY_LEARNING_MAX_EPISODES by default.
 * @return A list of episode dicts, newest first; NULL with a pending error.
 * @exception OSError when the database file cannot be created.
 * @exception SqliteError when the database fails.
 */

sp_val *episode_store_recent(struct episode_store *self, const char *root, int64_t limit)
{
	sp_val *rows, *row, *episodes = spv_list();
	struct sp_sql *db;
	char *workspace = workspace_of(root);

	if (!workspace)
		return NULL;

	if (limit < 1)
		limit = 1;

	if (limit > TRAJECTORY_LEARNING_MAX_EPISODES)
		limit = TRAJECTORY_LEARNING_MAX_EPISODES;

	db = store_open(self);

	if (!db)
		return NULL;

	rows = sp_sql_query_all(
		db, "SELECT body FROM episodes WHERE workspace=? ORDER BY seq DESC LIMIT ?",
		spv_list_of(2, spv_str(workspace), spv_int(limit)));

	if (store_close(db) < 0)
		return NULL;

	SPV_LIST_FOREACH(rows, row) {
		sp_val *body = sp_sql_row_at(row, 0);
		sp_val *episode;

		if (!spv_is_str(body) || sp_cplen(spv_as_str(body)) > 16384)
			continue;

		episode = sp_json_loads(spv_as_str(body));

		if (!episode && sp_err()) {
			if (!sp_err_is(&ValueError) && !sp_err_is(&JSONDecodeError) &&
			    !sp_err_is(&RecursionError))
				return NULL;

			sp_err_clear();
			continue;
		}

		if (valid(episode))
			spv_append(episodes, episode);
	}

	return episodes;
}

/**
 * @brief Tells whether an episode remembers a script that is unchanged now.
 *
 * @param root     Project root.
 * @param episode  Valid episode dict.
 * @return true when one candidate's fingerprint still matches.
 */

static bool has_candidate(const char *root, const sp_val *episode)
{
	sp_val *candidate;

	SPV_LIST_FOREACH(spv_get(episode, "candidates"), candidate) {
		char *print = fingerprint(root, spv_get_str(candidate, "path"));

		if (print && sp_streq(print, spv_get_str(candidate, "sha256")))
			return true;
	}

	return false;
}

/**
 * @brief One recalled episode with its similarity.
 */

struct scored {
	double score;
	sp_val *episode;
};

/**
 * @brief Orders scored episodes by decreasing score.
 *
 * @param a    First struct scored *.
 * @param b    Second struct scored *.
 * @param ctx  Unused.
 * @return Negative when a scores higher.
 */

static int scored_cmp(const void *a, const void *b, void *ctx)
{
	double x = ((const struct scored *)a)->score, y = ((const struct scored *)b)->score;

	return (y > x) - (y < x);
}

/**
 * @brief Renders episodes as the advisory note.
 *
 * @param root      Project root, to check script fingerprints.
 * @param selected  Valid episode dicts.
 * @return The note; "" when there is nothing to say.
 */

static char *render(const char *root, const struct sp_vec *selected)
{
	struct sp_strv *lines = sp_strv_new();
	bool masked = false, blocked = false;
	size_t i;

	for (i = 0; i < selected->len; i++) {
		const sp_val *e = static_cast<const sp_val*>(selected->items[i]);
		sp_val *c = spv_get(e, "counts");
		sp_val *candidate;

#define N(name) ((long long)spv_get_int(c, name, 0))
		sp_strv_push(lines,
			     sp_fmt("- Past task %s (%s, stop %s; core verdict %s): "
				    "%lld actions, %lld completed model calls, "
				    "%lld terminal, %lld refused, "
				    "%lld incomplete, %lld masked, "
				    "%lld observed nonzero and %lld zero exits, "
				    "%lld observed mutation actions, %lld relevant check passes.",
				    spv_get_str(e, "task_id"), spv_get_str(e, "task_status"),
				    spv_get_str(e, "reason"), spv_get_str(e, "verdict"),
				    N("actions"), N("model_calls"), N("terminal"), N("refused"),
				    N("incomplete"), N("masked"), N("actual_nonzero"),
				    N("actual_zero"), N("mutations"), N("relevant_verification")));
		masked = masked || N("masked");
		blocked = blocked || N("refused") || N("incomplete");
#undef N

		SPV_LIST_FOREACH(spv_get(e, "candidates"), candidate) {
			char *print = fingerprint(root, spv_get_str(candidate, "path"));

			if (print && sp_streq(print, spv_get_str(candidate, "sha256")))
				sp_strv_push(
					lines,
					sp_fmt("  Prior direct invocation ./%s exited %lld "
					       "(action %s); current script fingerprint matches "
					       "the post-call observation.",
					       spv_get_str(candidate, "path"),
					       (long long)spv_get_int(candidate, "exit_code", 0),
					       spv_get_str(candidate, "action_id")));
		}
	}

	if (!lines->len)
		return (char*)"";

	/* Fixed advice derived from observed failure modes, not from model prose. */

	if (masked)
		sp_strv_push(lines,
			     "Prior status masking was observed: prefer the direct check "
			     "without a pipeline or trailing echo. A captured status must be "
			     "the actual tool exit.");

	if (blocked)
		sp_strv_push(lines, "Prior refusals or incomplete executions were observed: "
				    "separate the execution boundary from the source diagnostic "
				    "before changing code.");

	return sp_cat("Past trajectory observations (advisory only):\n", sp_join("\n", lines),
		      "\nThese are not current evidence or execution authorization. A nonzero exit "
		      "is an observed status, not necessarily a failed task; a completed task "
		      "does not establish correctness. Inspect relevant scripts and revalidate "
		      "under current conditions; do not repeat a prior command merely because it "
		      "is listed.",
		      NULL);
}

/**
 * @brief Recalls the past episodes that resemble a request.
 *
 * One slot is reserved for a relevant episode whose script is unchanged.
 *
 * @param self     Store.
 * @param root     Project root identifying the workspace.
 * @param request  Text of the new request.
 * @return The advisory note, "" when nothing is similar enough; NULL with a
 *         pending error.
 * @exception OSError when the database file cannot be created.
 * @exception SqliteError when the database fails.
 */

char *episode_store_recall(struct episode_store *self, const char *root, const char *request)
{
	struct sp_set *wanted = sp_set_from_strv(request_digests(request));
	struct sp_vec *scored = sp_vec_new(), *selected = sp_vec_new();
	sp_val *episodes, *episode;
	bool any = false;
	size_t i;

	if (sp_set_len(wanted) < 2)
		return (char*)"";

	episodes = episode_store_recent(self, root, TRAJECTORY_LEARNING_MAX_EPISODES);

	if (!episodes)
		return NULL;

	SPV_LIST_FOREACH(episodes, episode) {
		struct sp_set *previous = sp_set_from_strv(spv_to_strv(spv_get(episode,
										"token_digests")));
		size_t shared = sp_set_len(sp_set_intersection(wanted, previous));
		double score = (double)shared / (double)sp_set_len(sp_set_union(wanted, previous));
		double coverage = (double)shared / (double)sp_set_len(wanted);

		/*
		 * A concise follow-up can name the same task without repeating the
		 * original long instructions: enough shared tokens covering most of
		 * the new request count as similar.
		 */

		if (shared >= 3 && coverage >= 0.6 && 0.6 * coverage > score)
			score = 0.6 * coverage;

		if (shared >= 2 && score >= TRAJECTORY_LEARNING_MIN_SIMILARITY) {
			struct scored *s = SP_NEW(struct scored);

			s->score = score;
			s->episode = episode;
			sp_vec_push(scored, s);
		}
	}

	sp_vec_sort(scored, scored_cmp, NULL);

	for (i = 0; i < scored->len && i < TRAJECTORY_LEARNING_MAX_RECALL; i++)
		sp_vec_push(selected, ((struct scored *)scored->items[i])->episode);

	/*
	 * A close but uninformative episode must not crowd out a reusable direct
	 * observation: one slot goes to a still-current script from a relevant
	 * episode, without treating its exit as a reward.
	 */

	for (i = 0; i < selected->len; i++)
		any = any || has_candidate(root, static_cast<const sp_val*>(selected->items[i]));

	if (selected->len && !any) {
		for (i = TRAJECTORY_LEARNING_MAX_RECALL; i < scored->len && i < 12; i++) {
			sp_val *e = ((struct scored *)scored->items[i])->episode;

			if (has_candidate(root, e)) {
				selected->items[selected->len - 1] = e;
				break;
			}
		}
	}

	return render(root, selected);
}

/**
 * @brief Describes the most recent episodes for the operator.
 *
 * @param self   Store.
 * @param root   Project root identifying the workspace.
 * @param limit  Most episodes to show; 5 by default.
 * @return The note, or "(no recorded trajectories)"; NULL with a pending error.
 * @exception OSError when the database file cannot be created.
 * @exception SqliteError when the database fails.
 */

char *episode_store_inspect(struct episode_store *self, const char *root, int64_t limit)
{
	sp_val *episodes = episode_store_recent(self, root, limit);
	struct sp_vec *selected = sp_vec_new();
	sp_val *episode;
	char *text;

	if (!episodes)
		return NULL;

	SPV_LIST_FOREACH(episodes, episode)
		sp_vec_push(selected, episode);

	text = render(root, selected);

	return const_cast<char*>(*text ? text : "(no recorded trajectories)");
}

/**
 * @brief Reports a harness event to the context's observer, when it has one.
 *
 * @param context   Agent context.
 * @param kind      Event kind.
 * @param metadata  Event metadata dict.
 */

static void notice(struct agent_context *context, const char *kind, const sp_val *metadata)
{
	if (context->observer && context->observer->notice)
		context->observer->notice(context->observer->self, kind, metadata);
}

/**
 * @brief Records the task's episode once, at the actual task boundary.
 *
 * Covers deferred turns too: the collector is detached from the context
 * first, so a controller wrapping a direct run never records a second time.
 * Failures are reported to the observer and never propagate.
 *
 * @param context  Agent context holding the collector and the store.
 * @param result   Result of the run.
 * @param status   Final task status.
 */

void trajectory_learning_finalize_context(struct agent_context *context,
					  const struct agent_result *result, const char *status)
{
	struct episode_collector *collector = context->trajectory_learning_collector;
	struct episode_store *store = context->trajectory_learning_store;
	const char *verdict;
	sp_val *episode;

	if (!collector || !store)
		return;

	/* Never record a second time for a controller wrapping a direct run. */

	context->trajectory_learning_collector = NULL;
	verdict = context->core_verdict ? context->core_verdict->state : "UNVERIFIED";
	episode = episode_collector_finish(
		collector, agent_context_task_id(context),
		runtime_terminal_reason_str(result->terminal_reason), verdict,
		spv_get_int(collector->counts, "model_calls", 0), status);

	if ((spv_get_int(spv_get(episode, "counts"), "actions", 0) ||
	     spv_has(episode, "strategy_trial")) &&
	    episode_store_record(store, context->project_root, episode)) {
		notice(context, "trajectory_learning_recorded",
		       spv_dict_of("actions", spv_get(spv_get(episode, "counts"), "actions"),
				   "reason", spv_get(episode, "reason"), NULL));
		return;
	}

	if (sp_err()) {
		const char *category = sp_err_type()->name;

		sp_err_clear();
		notice(context, "trajectory_learning_error",
		       spv_dict_of("stage", spv_str("record"), "error_category",
				   spv_str(category), NULL));
	}
}
