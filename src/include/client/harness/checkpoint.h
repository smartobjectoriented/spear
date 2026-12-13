/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Task-owned filesystem checkpoints, independent of any version control.
 *
 * Checkpoint storage is deliberately outside the workspace. A manager only
 * captures and restores paths beneath its configured roots, and a rollback
 * checks every path for conflicts before it writes anything: all or nothing
 * by default.
 */

#ifndef HARNESS_CHECKPOINT_H
#define HARNESS_CHECKPOINT_H

#include <common/sp.h>

/** Version of the metadata.json layout. */

#define CHECKPOINT_CHECKPOINT_SCHEMA_VERSION 1

/** A checkpoint operation was refused or its stored state is unusable. */

SP_EXC_DECLARE(CheckpointError);

/** A checkpoint operation met a conflicting state. */

SP_EXC_DECLARE(CheckpointConflict);

/**
 * @brief Life cycle of a checkpoint.
 */

enum checkpoint_status {
	CHECKPOINT_STATUS_ACTIVE,      /**< "active" */
	CHECKPOINT_STATUS_FINALIZED,   /**< "finalized" */
	CHECKPOINT_STATUS_ROLLED_BACK, /**< "rolled_back" */
	CHECKPOINT_STATUS_CONFLICT,    /**< "conflict" */
};

/**
 * @brief The stored value of a checkpoint status.
 *
 * @param status  The status.
 * @return Its value, a static string.
 */

const char *checkpoint_status_str(enum checkpoint_status status);

/**
 * @brief Reads a checkpoint status from its stored value.
 *
 * @param value  The value; NULL names no status.
 * @param out    Receives the status on success.
 * @return true when the value names a status.
 */

bool checkpoint_status_parse(const char *value, enum checkpoint_status *out);

/**
 * @brief What a task did to a captured path.
 */

enum mutation_type {
	MUTATION_TYPE_NONE,     /**< No mutation recorded; stored as null. */
	MUTATION_TYPE_MODIFIED, /**< "modified" */
	MUTATION_TYPE_CREATED,  /**< "created" */
	MUTATION_TYPE_DELETED,  /**< "deleted" */
};

/**
 * @brief The stored value of a mutation type.
 *
 * @param type  The mutation type.
 * @return Its value, a static string; NULL for MUTATION_TYPE_NONE.
 */

const char *mutation_type_str(enum mutation_type type);

/**
 * @brief Reads a mutation type from its stored value.
 *
 * @param value  The value; NULL names no type.
 * @param out    Receives the type on success, never MUTATION_TYPE_NONE.
 * @return true when the value names a mutation type.
 */

bool mutation_type_parse(const char *value, enum mutation_type *out);

/**
 * @brief Outcome of a rollback for one path.
 */

enum path_rollback_status {
	PATH_ROLLBACK_STATUS_RESTORED,             /**< "restored" */
	PATH_ROLLBACK_STATUS_REMOVED_CREATED_FILE, /**< "removed_created_file" */
	PATH_ROLLBACK_STATUS_ALREADY_ORIGINAL,     /**< "already_original" */
	PATH_ROLLBACK_STATUS_CONFLICT,             /**< "conflict" */
	PATH_ROLLBACK_STATUS_MISSING,              /**< "missing" */
	PATH_ROLLBACK_STATUS_ERROR,                /**< "error" */
};

/**
 * @brief The value of a path rollback status.
 *
 * @param status  The status.
 * @return Its value, a static string.
 */

const char *path_rollback_status_str(enum path_rollback_status status);

/**
 * @brief Reads a path rollback status from its value.
 *
 * @param value  The value; NULL names no status.
 * @param out    Receives the status on success.
 * @return true when the value names a status.
 */

bool path_rollback_status_parse(const char *value, enum path_rollback_status *out);

/**
 * @brief Outcome of a whole rollback.
 */

enum rollback_status {
	ROLLBACK_STATUS_SUCCESS,  /**< "success" */
	ROLLBACK_STATUS_PARTIAL,  /**< "partial" */
	ROLLBACK_STATUS_CONFLICT, /**< "conflict" */
	ROLLBACK_STATUS_FAILED,   /**< "failed" */
};

/**
 * @brief The value of a rollback status.
 *
 * @param status  The status.
 * @return Its value, a static string.
 */

const char *rollback_status_str(enum rollback_status status);

/**
 * @brief Reads a rollback status from its value.
 *
 * @param value  The value; NULL names no status.
 * @param out    Receives the status on success.
 * @return true when the value names a status.
 */

bool rollback_status_parse(const char *value, enum rollback_status *out);

/**
 * @brief One captured path: what it was before the task, and what the task left.
 */

struct checkpoint_path {
	const char *relative_path;        /**< Key: workspace-relative, or absolute elsewhere. */
	bool original_exists;             /**< The file existed when it was captured. */
	const char *original_hash;        /**< SHA-256 of the original; NULL when there was none. */
	const char *blob_name;            /**< Blob of the original; NULL when there was none. */
	sp_val *original_mode;            /**< Permission bits, an int; NULL when there was none. */
	const char *post_mutation_hash;   /**< SHA-256 the task left; NULL when deleted or unset. */
	enum mutation_type mutation_type; /**< MUTATION_TYPE_NONE until a mutation is recorded. */
	const char *action_id;            /**< Action that mutated the path; NULL until then. */
};

/**
 * @brief Builds a captured path with its defaults: no mutation recorded.
 *
 * @return The path record; the caller fills the capture fields.
 */

struct checkpoint_path *checkpoint_path_new(void);

/**
 * @brief The path record as stored in the checkpoint metadata.
 *
 * @param self  The path record.
 * @return A dict with the record's eight fields, in declaration order.
 */

sp_val *checkpoint_path_to_val(const struct checkpoint_path *self);

/**
 * @brief Reads a path record from checkpoint metadata.
 *
 * @param raw  The stored dict.
 * @return The path record; NULL with a pending error on failure.
 * @exception CheckpointError when a required field is missing or malformed.
 */

struct checkpoint_path *checkpoint_path_from_val(const sp_val *raw);

/**
 * @brief One task's checkpoint: its identity, its status and the paths it captured.
 */

struct checkpoint {
	const char *checkpoint_id;
	const char *task_id;
	const char *session_id;
	const char *created_at;       /**< UTC ISO 8601 time, to the millisecond. */
	enum checkpoint_status status; /**< CHECKPOINT_STATUS_ACTIVE at creation. */
	struct sp_map *paths;         /**< struct checkpoint_path * by relative_path. */
};

/**
 * @brief Builds an active checkpoint with no captured path.
 *
 * @return The checkpoint; the caller fills its identity fields.
 */

struct checkpoint *checkpoint_new(void);

/**
 * @brief The checkpoint as stored in metadata.json.
 *
 * @param self  The checkpoint.
 * @return A dict: schema_version, the identity fields, status and paths.
 */

sp_val *checkpoint_to_val(const struct checkpoint *self);

/**
 * @brief Reads a checkpoint from its stored metadata.
 *
 * @param raw  The stored dict.
 * @return The checkpoint; NULL with a pending error on failure.
 * @exception CheckpointError when the schema version is not supported, a field
 *            is missing or malformed, an identifier is invalid, or a path's
 *            key differs from its relative_path.
 */

struct checkpoint *checkpoint_from_val(const sp_val *raw);

/**
 * @brief What a rollback did, or would not do, to one path.
 */

struct path_rollback_result {
	const char *path;
	enum path_rollback_status status;
	const char *summary; /**< Why, for a path that was not restored; NULL otherwise. */
};

/**
 * @brief Builds an empty path result.
 *
 * @return The result; the caller fills path and status.
 */

struct path_rollback_result *path_rollback_result_new(void);

/**
 * @brief What a rollback did as a whole.
 */

struct rollback_result {
	const char *checkpoint_id;
	enum rollback_status status;
	struct sp_vec *paths; /**< struct path_rollback_result *, in capture order. */
};

/**
 * @brief Builds an empty rollback result.
 *
 * @return The result, with an empty list of paths.
 */

struct rollback_result *rollback_result_new(void);

/**
 * @brief The rollback result as a dict.
 *
 * @param self  The result.
 * @return A dict: checkpoint_id, status, and paths as a list of
 *         {path, status, summary}.
 */

sp_val *rollback_result_to_val(const struct rollback_result *self);

/**
 * @brief Filesystem-backed checkpoints scoped to one authorized workspace.
 */

struct checkpoint_manager {
	const char *storage_root;    /**< Resolved directory holding every checkpoint. */
	const char *workspace;       /**< Resolved primary workspace. */
	struct sp_strv *extra_roots; /**< Resolved secondary writable roots that exist. */
};

/**
 * @brief Builds a manager and creates its private storage directory.
 *
 * @param storage_root  Directory for the checkpoints, outside the workspace.
 * @param workspace     Primary workspace; must exist.
 * @param extra_roots   Other writable roots; NULL for none. One that does not
 *                      exist, is not a directory or is the workspace is left out.
 * @return The manager; NULL with a pending error on failure.
 * @exception CheckpointError when the workspace is not a directory.
 * @exception OSError when the workspace does not resolve or the storage
 *            directory cannot be created.
 */

struct checkpoint_manager *checkpoint_manager_new(const char *storage_root,
						  const char *workspace,
						  const struct sp_strv *extra_roots);

/**
 * @brief Opens a new active checkpoint for a task and stores it.
 *
 * @param self        The manager.
 * @param task_id     Task identifier.
 * @param session_id  Session identifier.
 * @return The checkpoint; NULL with a pending error on failure.
 * @exception CheckpointError when an identifier is invalid.
 * @exception OSError when the checkpoint directory cannot be written.
 */

struct checkpoint *checkpoint_manager_begin_checkpoint(struct checkpoint_manager *self,
						       const char *task_id,
						       const char *session_id);

/**
 * @brief Loads a stored checkpoint by its identifier, whatever its session.
 *
 * @param self           The manager.
 * @param checkpoint_id  Identifier of the checkpoint.
 * @param task_id        Task the checkpoint must belong to; NULL for any.
 * @param session_id     Session the checkpoint must belong to; NULL for any.
 * @return The checkpoint; NULL with a pending error on failure.
 * @exception CheckpointError when the identifier is invalid, no single
 *            checkpoint has it, its metadata is malformed, or it belongs to
 *            another task or session.
 */

struct checkpoint *checkpoint_manager_load(struct checkpoint_manager *self,
					   const char *checkpoint_id, const char *task_id,
					   const char *session_id);

/**
 * @brief Records a file's pre-task content so it can be restored later.
 *
 * The first capture of a path is its original: a later one returns the
 * existing record unchanged.
 *
 * @param self        The manager.
 * @param checkpoint  An active checkpoint.
 * @param target      Path to capture, absolute or relative to the workspace.
 * @return The path record; NULL with a pending error on failure.
 * @exception CheckpointError when the checkpoint is not active, the target
 *            escapes the writable roots, crosses a symlink, lies in the
 *            checkpoint storage, or is not a regular file.
 * @exception OSError when the file or the storage cannot be read or written.
 */

struct checkpoint_path *checkpoint_manager_capture(struct checkpoint_manager *self,
						   struct checkpoint *checkpoint,
						   const char *target);

/**
 * @brief Records what a mutation left behind, so a rollback can detect interference.
 *
 * @param self           The manager.
 * @param checkpoint     An active checkpoint.
 * @param target         The mutated path, captured beforehand.
 * @param action_id      Action that made the mutation.
 * @param mutation_type  What was done; MUTATION_TYPE_NONE infers it from what
 *                       the file was and now is.
 * @return 0 on success; -1 with a pending error on failure.
 * @exception CheckpointError when the checkpoint is not active, the path was
 *            not captured, or the target is invalid or not a regular file.
 * @exception OSError when the file or the storage cannot be read or written.
 */

int checkpoint_manager_record_mutation(struct checkpoint_manager *self,
				       struct checkpoint *checkpoint, const char *target,
				       const char *action_id, enum mutation_type mutation_type);

/**
 * @brief Closes an active checkpoint: its changes are kept.
 *
 * @param self        The manager.
 * @param checkpoint  An active checkpoint.
 * @return 0 on success; -1 with a pending error on failure.
 * @exception CheckpointError when the checkpoint is not active.
 * @exception OSError when the storage cannot be written.
 */

int checkpoint_manager_finalize(struct checkpoint_manager *self, struct checkpoint *checkpoint);

/**
 * @brief Puts every mutated file back.
 *
 * A file that no longer matches what the task left was changed by someone
 * else and is reported as a conflict, never overwritten. With
 * all_or_nothing, one such path refuses the whole rollback before anything
 * is written.
 *
 * @param self            The manager.
 * @param checkpoint      An active or conflicted checkpoint.
 * @param all_or_nothing  Refuse everything when one path cannot be restored;
 *                        callers wanting the default pass true.
 * @return The rollback result; NULL with a pending error on failure.
 * @exception CheckpointError when the checkpoint is finalized or already
 *            rolled back.
 * @exception OSError when the storage cannot be written.
 */

struct rollback_result *checkpoint_manager_rollback(struct checkpoint_manager *self,
						    struct checkpoint *checkpoint,
						    bool all_or_nothing);

/**
 * @brief The checkpoint as a dict, for display.
 *
 * @param self        The manager.
 * @param checkpoint  The checkpoint.
 * @return The same dict as checkpoint_to_val().
 */

sp_val *checkpoint_manager_inspect(struct checkpoint_manager *self,
				   const struct checkpoint *checkpoint);

/**
 * @brief Reads captured pre-task bytes without exposing checkpoint paths.
 *
 * NULL without a pending error means the file did not exist before the
 * task: test sp_err() to tell it from a failure.
 *
 * @param self           The manager.
 * @param checkpoint     The checkpoint, verified against the stored one.
 * @param relative_path  Key of a captured path.
 * @return The original content; NULL when there was none or on failure.
 * @exception CheckpointError when the checkpoint is not the stored one, the
 *            path is not captured, or the blob reference or hash is wrong.
 * @exception OSError when the blob cannot be read.
 */

struct sp_bytes *checkpoint_manager_original_bytes(struct checkpoint_manager *self,
						   struct checkpoint *checkpoint,
						   const char *relative_path);

/**
 * @brief Reads current workspace bytes through the manager's scoped path gate.
 *
 * NULL without a pending error means the file does not exist now: test
 * sp_err() to tell it from a failure.
 *
 * @param self           The manager.
 * @param checkpoint     The checkpoint, verified against the stored one.
 * @param relative_path  Key of a captured path.
 * @return The current content; NULL when there is none or on failure.
 * @exception CheckpointError when the checkpoint is not the stored one, the
 *            path is not captured, no longer resolves to its key, or is not a
 *            regular file.
 * @exception OSError when the file cannot be read.
 */

struct sp_bytes *checkpoint_manager_current_bytes(struct checkpoint_manager *self,
						  struct checkpoint *checkpoint,
						  const char *relative_path);

#endif
