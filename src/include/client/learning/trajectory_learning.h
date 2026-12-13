/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bounded, advisory memory of observed coding trajectories.
 *
 * No model-generated lesson is promoted to fact. The raw audit and the
 * training datasets remain separate. A previous observation is never current
 * verification, permission, or an instruction to execute a command.
 */

#ifndef LEARNING_TRAJECTORY_LEARNING_H
#define LEARNING_TRAJECTORY_LEARNING_H

#include <common/sp.h>

struct agent_context;
struct agent_result;
struct tool_record;
struct trial;

/** Version of the stored episode format. */

#define TRAJECTORY_LEARNING_SCHEMA_VERSION 1

/** Most request word digests kept per episode. */

#define TRAJECTORY_LEARNING_MAX_TOKENS 64

/** Most episodes kept per workspace. */

#define TRAJECTORY_LEARNING_MAX_EPISODES 128

/** Most directly invoked scripts remembered per episode. */

#define TRAJECTORY_LEARNING_MAX_CANDIDATES 3

/** Largest script that is fingerprinted. */

#define TRAJECTORY_LEARNING_MAX_SCRIPT_BYTES (1024 * 1024)

/** Most episodes recalled for one request. */

#define TRAJECTORY_LEARNING_MAX_RECALL 2

/** Lowest similarity at which an episode is recalled. */

#define TRAJECTORY_LEARNING_MIN_SIMILARITY 0.18

/** Pattern a stored digest must match entirely. */

#define TRAJECTORY_LEARNING_HEX "[0-9a-f]{64}"

/** Pattern a task or action identifier must match entirely. */

#define TRAJECTORY_LEARNING_ID "[A-Za-z0-9_-]{1,128}"

/** Pattern each component of a remembered script path must match entirely. */

#define TRAJECTORY_LEARNING_PART "[A-Za-z0-9][A-Za-z0-9._-]{0,79}"

/**
 * @brief Gives the names of the counters an episode carries.
 *
 * @return The ten counter names, from "actions" to "model_calls".
 */

const struct sp_strv *trajectory_learning_counts(void);

/**
 * @brief Gives the stop reasons an episode may record.
 *
 * @return The set of reasons.
 */

const struct sp_set *trajectory_learning_reasons(void);

/**
 * @brief Gives the core verdicts an episode may record.
 *
 * @return The set "NO_CHANGE", "UNVERIFIED", "VERIFIED".
 */

const struct sp_set *trajectory_learning_verdicts(void);

/**
 * @brief Gives the task statuses an episode may record.
 *
 * @return The set of statuses.
 */

const struct sp_set *trajectory_learning_task_statuses(void);

/**
 * @brief Gives the request words too common to identify a task.
 *
 * @return The set of stop words.
 */

const struct sp_set *trajectory_learning_stop(void);

/**
 * @brief Gives the fragments that disqualify a script path from being remembered.
 *
 * @return The fragments, lower case.
 */

const struct sp_strv *trajectory_learning_sensitive(void);

/**
 * @brief Counts what one task did, to be stored as an episode.
 */

struct episode_collector {
	struct trial *strategy_trial; /**< NULL outside a strategy experiment */
	const char *root;
	struct sp_strv *tokens; /**< digests of the request's words */
	sp_val *counts;         /**< dict: counter name -> int */
	sp_val *candidates;     /**< dict: script path -> candidate dict */
};

/**
 * @brief Creates a collector for one task.
 *
 * @param root            Project root; stored resolved.
 * @param request         Text of the request.
 * @param strategy_trial  Trial observed alongside; NULL when there is none.
 * @return The collector.
 */

struct episode_collector *episode_collector_new(const char *root, const char *request,
						struct trial *strategy_trial);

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
			      int64_t generation_after);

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
				 const char *task_status);

/**
 * @brief Episodes of every workspace, in one local database.
 *
 * Creating the store touches nothing: the file is opened per operation.
 */

struct episode_store {
	const char *db_path;
};

/**
 * @brief Creates a store.
 *
 * @param db_path  Database file; stored absolute.
 * @return The store.
 */

struct episode_store *episode_store_new(const char *db_path);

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

bool episode_store_record(struct episode_store *self, const char *root, const sp_val *episode);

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

sp_val *episode_store_recent(struct episode_store *self, const char *root, int64_t limit);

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

char *episode_store_recall(struct episode_store *self, const char *root, const char *request);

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

char *episode_store_inspect(struct episode_store *self, const char *root, int64_t limit);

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
					  const struct agent_result *result, const char *status);

#endif
