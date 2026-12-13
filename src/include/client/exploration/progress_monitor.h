/* SPDX-License-Identifier: Apache-2.0 */
/* Deterministic action fingerprinting and conservative stall detection. */

#ifndef EXPLORATION_PROGRESS_MONITOR_H
#define EXPLORATION_PROGRESS_MONITOR_H

#include <common/sp.h>

/**
 * @brief Lists the blocks of a file a windowed read puts in front of the model.
 *
 * Every look at a file is one action, but each window of a long file is
 * content the task had not seen, and unseen content is progress. So a
 * windowed read yields its blocks as evidence.
 *
 * @param command  Shell command.
 * @return "<path>#L<line>" per block of 100 lines, or "<path>#tail<n>" for
 *         the last lines; empty when the command is not a windowed read.
 */

struct sp_strv *progress_monitor_read_evidence(const char *command);

/**
 * @brief Gives an action an identity, so the same action twice is recognisable.
 *
 * Reading one file with different programs is the same action; any other
 * command is identified by its normalised text.
 *
 * @param tool_name  Tool name.
 * @param arguments  Arguments of the call, a dict.
 * @return The fingerprint.
 */

char *progress_monitor_action_fingerprint(const char *tool_name, const sp_val *arguments);

/**
 * @brief What the monitor concluded from one action.
 */

struct progress_observation {
	const char *fingerprint;
	bool repeated;
	int64_t consecutive_without_progress;
	bool stalled;
};

/**
 * @brief Allocates an empty observation.
 *
 * @return A zeroed observation.
 */

struct progress_observation *progress_observation_new(void);

/**
 * @brief Counts consecutive actions that gained nothing.
 */

struct progress_monitor {
	int64_t stall_threshold;
	const char *last_fingerprint; /**< internal: NULL before the first action */
	int64_t without_progress;     /**< internal */
	struct sp_set *evidence;      /**< internal: everything the task has been shown */
};

/**
 * @brief Options of progress_monitor_observe_action().
 *
 * Every field is used as given: start from
 * PROGRESS_MONITOR_OBSERVE_ACTION_DEFAULTS, since a zeroed struct does not
 * include read windows.
 */

struct progress_monitor_observe_action_opts {
	const struct sp_strv *evidence; /**< paths and results the action produced */
	bool mutation;
	bool verification;
	bool fruitless;            /**< the result had already been given to the turn */
	bool include_read_windows; /**< count unseen windows of a read as evidence */
};

/** Initializer holding the default options: no evidence, read windows included. */

#define PROGRESS_MONITOR_OBSERVE_ACTION_DEFAULTS { .include_read_windows = true }

/**
 * @brief Creates a monitor.
 *
 * The threshold is read from SPEAR_STALL_THRESHOLD and is 8 without it.
 *
 * @return The monitor; NULL with a pending error on failure.
 * @exception ValueError when the threshold is not a number or is below 2.
 */

struct progress_monitor *progress_monitor_new(void);

/**
 * @brief Records one action and says whether the task is getting anywhere.
 *
 * Progress is anything the task did not already have: a change, a
 * verification, or evidence it had not seen. A repeat or a fruitless action
 * accumulates; a different action that is not known to be fruitless resets.
 *
 * @param self       Monitor.
 * @param tool_name  Tool name.
 * @param arguments  Arguments of the call, a dict.
 * @param opts       Evidence and flags; NULL for the defaults.
 * @return The observation.
 */

struct progress_observation *
progress_monitor_observe_action(struct progress_monitor *self, const char *tool_name,
				const sp_val *arguments,
				const struct progress_monitor_observe_action_opts *opts);

/**
 * @brief Records an action by the novelty of its output, not its spelling.
 *
 * A successful new nonempty result is evidence of exploration; repeated
 * output, empty output and failures are not progress.
 *
 * @param self          Monitor.
 * @param tool_name     Tool name.
 * @param arguments     Arguments of the call, a dict.
 * @param result        Text the model read; NULL reads as "".
 * @param ok            Whether the call succeeded.
 * @param mutation      Whether a change was observed.
 * @param verification  Whether the call is a relevant verification.
 * @return The observation.
 */

struct progress_observation *
progress_monitor_observe_core_result(struct progress_monitor *self, const char *tool_name,
				     const sp_val *arguments, const char *result, bool ok,
				     bool mutation, bool verification);

/**
 * @brief Records progress made outside an action.
 *
 * @param self      Monitor.
 * @param evidence  What was gained; NULL or "" only resets the count.
 */

void progress_monitor_record_progress(struct progress_monitor *self, const char *evidence);

/**
 * @brief Gives the number of consecutive actions without progress.
 *
 * @param self  Monitor.
 * @return The count.
 */

int64_t progress_monitor_consecutive_without_progress(const struct progress_monitor *self);

/**
 * @brief Renders the monitor state for a session snapshot.
 *
 * @param self  Monitor.
 * @return A dict with the keys schema_version, stall_threshold,
 *         last_fingerprint, without_progress and evidence (sorted).
 */

sp_val *progress_monitor_to_dict(const struct progress_monitor *self);

/**
 * @brief Restores a monitor from a session snapshot.
 *
 * @param raw  State written by progress_monitor_to_dict().
 * @return The monitor; NULL with a pending error on failure.
 * @exception ValueError when the state is not a version-1 dict or a field is
 *            of the wrong kind.
 */

struct progress_monitor *progress_monitor_from_dict(const sp_val *raw);

#endif
