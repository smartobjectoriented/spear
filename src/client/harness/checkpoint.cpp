/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Task-owned filesystem checkpoints, independent of any version control.
 *
 * Checkpoint storage is deliberately outside the workspace. A manager only
 * captures and restores paths beneath its configured roots, and a rollback
 * checks every path for conflicts before it writes anything.
 */

#include <client/harness/checkpoint.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

#include <client/harness/sandbox/session_scratch.h>

#define ID "^[A-Za-z][A-Za-z0-9_-]{7,95}$"
#define BLOB "[0-9a-f]{64}\\.blob"

SP_EXC_DEFINE(CheckpointError, RuntimeError);
SP_EXC_DEFINE(CheckpointConflict, CheckpointError);

static const char *const status_values[] = { "active", "finalized", "rolled_back", "conflict" };
static const char *const mutation_values[] = { NULL, "modified", "created", "deleted" };
static const char *const path_status_values[] = {
	"restored", "removed_created_file", "already_original", "conflict", "missing", "error",
};
static const char *const rollback_values[] = { "success", "partial", "conflict", "failed" };

/**
 * @brief Finds a value in a table of enum values.
 *
 * @param values  The values, by enum order; NULL entries are skipped.
 * @param count   Number of values.
 * @param value   Value to look for; NULL finds nothing.
 * @param out     Receives the index found.
 * @return true when the value is in the table.
 */

static bool parse_value(const char *const *values, size_t count, const char *value, int *out)
{
	size_t i;

	for (i = 0; value && i < count; i++) {
		if (values[i] && sp_streq(values[i], value)) {
			*out = (int)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief The stored value of a checkpoint status.
 *
 * @param status  The status.
 * @return Its value, a static string.
 */

const char *checkpoint_status_str(enum checkpoint_status status)
{
	return status_values[status];
}

/**
 * @brief Reads a checkpoint status from its stored value.
 *
 * @param value  The value; NULL names no status.
 * @param out    Receives the status on success.
 * @return true when the value names a status.
 */

bool checkpoint_status_parse(const char *value, enum checkpoint_status *out)
{
	int found;

	if (!parse_value(status_values, SP_ARRAY_LEN(status_values), value, &found))
		return false;

	*out = (enum checkpoint_status)found;

	return true;
}

/**
 * @brief The stored value of a mutation type.
 *
 * @param type  The mutation type.
 * @return Its value, a static string; NULL for MUTATION_TYPE_NONE.
 */

const char *mutation_type_str(enum mutation_type type)
{
	return mutation_values[type];
}

/**
 * @brief Reads a mutation type from its stored value.
 *
 * @param value  The value; NULL names no type.
 * @param out    Receives the type on success, never MUTATION_TYPE_NONE.
 * @return true when the value names a mutation type.
 */

bool mutation_type_parse(const char *value, enum mutation_type *out)
{
	int found;

	if (!parse_value(mutation_values, SP_ARRAY_LEN(mutation_values), value, &found))
		return false;

	*out = (enum mutation_type)found;

	return true;
}

/**
 * @brief The value of a path rollback status.
 *
 * @param status  The status.
 * @return Its value, a static string.
 */

const char *path_rollback_status_str(enum path_rollback_status status)
{
	return path_status_values[status];
}

/**
 * @brief Reads a path rollback status from its value.
 *
 * @param value  The value; NULL names no status.
 * @param out    Receives the status on success.
 * @return true when the value names a status.
 */

bool path_rollback_status_parse(const char *value, enum path_rollback_status *out)
{
	int found;

	if (!parse_value(path_status_values, SP_ARRAY_LEN(path_status_values), value, &found))
		return false;

	*out = (enum path_rollback_status)found;

	return true;
}

/**
 * @brief The value of a rollback status.
 *
 * @param status  The status.
 * @return Its value, a static string.
 */

const char *rollback_status_str(enum rollback_status status)
{
	return rollback_values[status];
}

/**
 * @brief Reads a rollback status from its value.
 *
 * @param value  The value; NULL names no status.
 * @param out    Receives the status on success.
 * @return true when the value names a status.
 */

bool rollback_status_parse(const char *value, enum rollback_status *out)
{
	int found;

	if (!parse_value(rollback_values, SP_ARRAY_LEN(rollback_values), value, &found))
		return false;

	*out = (enum rollback_status)found;

	return true;
}

/**
 * @brief The current UTC time in ISO 8601, to the millisecond.
 *
 * @return The text, with its "+00:00" offset.
 */

static char *now(void)
{
	return sp_datetime_now_iso(true, "milliseconds");
}

/**
 * @brief The SHA-256 of some bytes, in hexadecimal.
 *
 * @param data  The bytes.
 * @return The digest.
 */

static char *digest(const struct sp_bytes *data)
{
	return sp_sha256_hex_bytes(data->data, data->len);
}

/**
 * @brief Checks that a value is a valid identifier.
 *
 * @param value  The value: an identifier is a string.
 * @param label  What it identifies, for the message.
 * @return The identifier; NULL with a pending error.
 * @exception CheckpointError "invalid <label>".
 */

static const char *validate_id(const sp_val *value, const char *label)
{
	if (!spv_is_str(value) || !sp_re_fullmatch_p(ID, 0, spv_as_str(value)))
		return static_cast<const char*>(sp_raise(&CheckpointError, "invalid %s", label));

	return spv_as_str(value);
}

/**
 * @brief Checks that a string is a valid identifier.
 *
 * @param value  The string; NULL is invalid.
 * @param label  What it identifies, for the message.
 * @return 0; -1 with a pending error.
 * @exception CheckpointError "invalid <label>".
 */

static int validate_id_str(const char *value, const char *label)
{
	return value && validate_id(spv_str(value), label) ? 0 : SP_RAISE_INT(&CheckpointError,
									   "invalid %s", label);
}

/**
 * @brief Builds a captured path with its defaults: no mutation recorded.
 *
 * @return The path record; the caller fills the capture fields.
 */

struct checkpoint_path *checkpoint_path_new(void)
{
	struct checkpoint_path *self = SP_NEW(struct checkpoint_path);

	self->relative_path = "";
	self->mutation_type = MUTATION_TYPE_NONE;

	return self;
}

/**
 * @brief An optional string as stored: null for NULL.
 *
 * @param text  The string, or NULL.
 * @return The value.
 */

static sp_val *optional(const char *text)
{
	return text ? spv_str(text) : NULL;
}

/**
 * @brief The path record as stored in the checkpoint metadata.
 *
 * @param self  The path record.
 * @return A dict with the record's eight fields, in declaration order.
 */

sp_val *checkpoint_path_to_val(const struct checkpoint_path *self)
{
	return spv_dict_of("relative_path", spv_str(self->relative_path),
			   "original_exists", spv_bool(self->original_exists),
			   "original_hash", optional(self->original_hash),
			   "blob_name", optional(self->blob_name),
			   "original_mode", self->original_mode,
			   "post_mutation_hash", optional(self->post_mutation_hash),
			   "mutation_type", optional(mutation_type_str(self->mutation_type)),
			   "action_id", optional(self->action_id), NULL);
}

/**
 * @brief An optional stored string: NULL for null, the text form otherwise.
 *
 * @param value  The stored value.
 * @return The string, or NULL.
 */

static const char *optional_str(const sp_val *value)
{
	return value ? spv_to_str(value) : NULL;
}

/**
 * @brief Name of a value's type, as an error about it names it.
 *
 * @param value  The value.
 * @return "str", "int", "NoneType" and the like.
 */

static const char *type_name(const sp_val *value)
{
	if (spv_is_none(value))
		return "NoneType";

	if (spv_is_bool(value))
		return "bool";

	if (spv_is_int(value))
		return "int";

	if (spv_is_float(value))
		return "float";

	if (spv_is_str(value))
		return "str";

	return spv_is_list(value) ? "list" : "dict";
}

/**
 * @brief Reads a path record from checkpoint metadata.
 *
 * @param raw  The stored dict.
 * @return The path record; NULL with a pending error on failure.
 * @exception CheckpointError when a required field is missing or malformed.
 */

struct checkpoint_path *checkpoint_path_from_val(const sp_val *raw)
{
	static const char *const required[] = { "relative_path", "original_exists" };
	struct checkpoint_path *self;
	const sp_val *mutation;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<struct checkpoint_path*>(sp_raise(&CheckpointError, "malformed checkpoint path: %s is not an object",
				type_name(raw)));

	mutation = spv_get(raw, "mutation_type");

	for (i = 0; i < SP_ARRAY_LEN(required); i++) {
		if (!spv_has(raw, required[i]))
			return static_cast<struct checkpoint_path*>(sp_raise(&CheckpointError, "malformed checkpoint path: '%s'",
					required[i]));
	}

	self = checkpoint_path_new();
	self->relative_path = spv_to_str(spv_get(raw, "relative_path"));
	self->original_exists = spv_truthy(spv_get(raw, "original_exists"));
	self->original_hash = optional_str(spv_get(raw, "original_hash"));
	self->blob_name = optional_str(spv_get(raw, "blob_name"));
	self->original_mode = spv_get(raw, "original_mode");
	self->post_mutation_hash = optional_str(spv_get(raw, "post_mutation_hash"));
	self->action_id = optional_str(spv_get(raw, "action_id"));

	if (spv_truthy(mutation) &&
	    (!spv_is_str(mutation) || !mutation_type_parse(spv_as_str(mutation),
							    &self->mutation_type)))
		return static_cast<struct checkpoint_path*>(sp_raise(&CheckpointError,
				"malformed checkpoint path: %s is not a valid MutationType",
				spv_repr(mutation)));

	return self;
}

/**
 * @brief Builds an active checkpoint with no captured path.
 *
 * @return The checkpoint; the caller fills its identity fields.
 */

struct checkpoint *checkpoint_new(void)
{
	struct checkpoint *self = SP_NEW(struct checkpoint);

	self->checkpoint_id = "";
	self->task_id = "";
	self->session_id = "";
	self->created_at = "";
	self->status = CHECKPOINT_STATUS_ACTIVE;
	self->paths = sp_map_new();

	return self;
}

/**
 * @brief The checkpoint as stored in metadata.json.
 *
 * @param self  The checkpoint.
 * @return A dict: schema_version, the identity fields, status and paths.
 */

sp_val *checkpoint_to_val(const struct checkpoint *self)
{
	sp_val *paths = spv_dict();
	const char *key;
	struct checkpoint_path *value;

	SP_MAP_FOREACH(self->paths, key, value)
		spv_set(paths, key, checkpoint_path_to_val(value));

	return spv_dict_of("schema_version", spv_int(CHECKPOINT_CHECKPOINT_SCHEMA_VERSION),
			   "checkpoint_id", spv_str(self->checkpoint_id),
			   "task_id", spv_str(self->task_id),
			   "session_id", spv_str(self->session_id),
			   "created_at", spv_str(self->created_at),
			   "status", spv_str(checkpoint_status_str(self->status)),
			   "paths", paths, NULL);
}

/**
 * @brief Reads a checkpoint from its stored metadata.
 *
 * @param raw  The stored dict.
 * @return The checkpoint; NULL with a pending error on failure.
 * @exception CheckpointError when the schema version is not supported, a field
 *            is missing or malformed, an identifier is invalid, or a path's
 *            key differs from its relative_path.
 */

struct checkpoint *checkpoint_from_val(const sp_val *raw)
{
	static const char *const ids[] = { "checkpoint_id", "task_id", "session_id" };
	const char *found[SP_ARRAY_LEN(ids)];
	struct checkpoint *self;
	const sp_val *paths, *status, *value;
	const char *key;
	struct checkpoint_path *item;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "unsupported checkpoint schema"));

	if (!spv_eq(spv_get(raw, "schema_version"), spv_int(CHECKPOINT_CHECKPOINT_SCHEMA_VERSION)))
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "unsupported checkpoint schema"));

	paths = spv_has(raw, "paths") ? spv_get(raw, "paths") : spv_dict();

	if (!spv_is_dict(paths))
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError,
				"malformed checkpoint metadata: paths must be an object"));

	for (i = 0; i < SP_ARRAY_LEN(ids); i++) {
		if (!spv_has(raw, ids[i]))
			return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "malformed checkpoint metadata: '%s'",
					ids[i]));

		found[i] = validate_id(spv_get(raw, ids[i]), ids[i]);

		if (!found[i])
			return NULL;
	}

	if (!spv_has(raw, "created_at"))
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "malformed checkpoint metadata: 'created_at'"));

	if (!spv_has(raw, "status"))
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "malformed checkpoint metadata: 'status'"));

	self = checkpoint_new();
	self->checkpoint_id = found[0];
	self->task_id = found[1];
	self->session_id = found[2];
	self->created_at = spv_to_str(spv_get(raw, "created_at"));
	status = spv_get(raw, "status");

	if (!spv_is_str(status) || !checkpoint_status_parse(spv_as_str(status), &self->status))
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError,
				"malformed checkpoint metadata: %s is not a valid CheckpointStatus",
				spv_repr(status)));

	SPV_DICT_FOREACH(paths, key, value) {
		item = checkpoint_path_from_val(value);

		if (!item)
			return NULL;

		sp_map_set(self->paths, key, item);
	}

	SP_MAP_FOREACH(self->paths, key, item) {
		if (!sp_streq(key, item->relative_path))
			return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "checkpoint path key mismatch"));
	}

	return self;
}

/**
 * @brief Builds an empty path result.
 *
 * @return The result; the caller fills path and status.
 */

struct path_rollback_result *path_rollback_result_new(void)
{
	struct path_rollback_result *self = SP_NEW(struct path_rollback_result);

	self->path = "";

	return self;
}

/**
 * @brief Builds a path result in one call.
 *
 * @param path     The path.
 * @param status   What was done.
 * @param summary  Why; NULL for nothing to say.
 * @return The result.
 */

static struct path_rollback_result *path_result(const char *path,
						enum path_rollback_status status,
						const char *summary)
{
	struct path_rollback_result *self = path_rollback_result_new();

	self->path = path;
	self->status = status;
	self->summary = summary;

	return self;
}

/**
 * @brief Builds an empty rollback result.
 *
 * @return The result, with an empty list of paths.
 */

struct rollback_result *rollback_result_new(void)
{
	struct rollback_result *self = SP_NEW(struct rollback_result);

	self->checkpoint_id = "";
	self->paths = sp_vec_new();

	return self;
}

/**
 * @brief The rollback result as a dict.
 *
 * @param self  The result.
 * @return A dict: checkpoint_id, status, and paths as a list of
 *         {path, status, summary}.
 */

sp_val *rollback_result_to_val(const struct rollback_result *self)
{
	sp_val *paths = spv_list();
	size_t i;

	for (i = 0; i < self->paths->len; i++) {
		const struct path_rollback_result *item = static_cast<const struct path_rollback_result*>(self->paths->items[i]);

		spv_append(paths, spv_dict_of("path", spv_str(item->path),
					      "status", spv_str(path_rollback_status_str(item->status)),
					      "summary", optional(item->summary), NULL));
	}

	return spv_dict_of("checkpoint_id", spv_str(self->checkpoint_id),
			   "status", spv_str(rollback_status_str(self->status)),
			   "paths", paths, NULL);
}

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
						  const struct sp_strv *extra_roots)
{
	struct checkpoint_manager *self = SP_NEW(struct checkpoint_manager);
	size_t i;

	self->storage_root = sp_path_resolve(storage_root, false);

	if (!self->storage_root)
		return NULL;

	self->workspace = sp_path_resolve(workspace, true);

	if (!self->workspace)
		return NULL;

	if (!sp_fs_is_dir(self->workspace))
		return static_cast<struct checkpoint_manager*>(sp_raise(&CheckpointError, "workspace must be a directory"));

	/*
	 * The declared corpora are writable roots too, and a mutation there
	 * deserves rollback like any other.
	 */

	self->extra_roots = sp_strv_new();

	for (i = 0; extra_roots && i < extra_roots->len; i++) {
		const char *resolved = sp_path_resolve(extra_roots->items[i], true);

		/* A corpus whose tree has gone. */

		if (!resolved) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();
			continue;
		}

		if (sp_fs_is_dir(resolved) && !sp_streq(resolved, self->workspace))
			sp_strv_push(self->extra_roots, resolved);
	}

	if (sp_fs_mkdir(self->storage_root, 0700, true, true) < 0 ||
	    sp_fs_chmod(self->storage_root, 0700) < 0)
		return NULL;

	return self;
}

static const char *directory_of(struct checkpoint_manager *self,
				const struct checkpoint *checkpoint, bool create);
static int save(struct checkpoint_manager *self, const struct checkpoint *checkpoint);
static int atomic_write(const char *path, const struct sp_bytes *data, const sp_val *mode);
static int require_active(const struct checkpoint *checkpoint);
static const char *target_of(struct checkpoint_manager *self, const char *target,
			     const char **relative);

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
						       const char *session_id)
{
	struct checkpoint *checkpoint;
	const char *directory;

	if (validate_id_str(task_id, "task_id") < 0 ||
	    validate_id_str(session_id, "session_id") < 0)
		return NULL;

	checkpoint = checkpoint_new();
	checkpoint->checkpoint_id = sp_cat("checkpoint_", sp_uuid4_hex(), NULL);
	checkpoint->task_id = task_id;
	checkpoint->session_id = session_id;
	checkpoint->created_at = now();
	directory = directory_of(self, checkpoint, true);

	if (!directory)
		return NULL;

	if (sp_fs_mkdir(sp_path_div(directory, "blobs", NULL), 0700, false, false) < 0)
		return NULL;

	if (save(self, checkpoint) < 0)
		return NULL;

	return checkpoint;
}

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
					   const char *session_id)
{
	struct sp_strv *matches;
	struct checkpoint *checkpoint;
	char *text;
	sp_val *raw;

	if (validate_id_str(checkpoint_id, "checkpoint_id") < 0)
		return NULL;

	/*
	 * Checkpoints live under their session, which the caller need not know,
	 * so the id is searched for. Two matches would make it ambiguous.
	 */

	matches = sp_fs_glob(self->storage_root, sp_fmt("*/%s/metadata.json", checkpoint_id));

	if (!matches)
		return NULL;

	if (matches->len != 1)
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "checkpoint not found"));

	text = sp_fs_read_text(matches->items[0]);

	if (!text)
		return NULL;

	raw = sp_json_loads(text);

	if (sp_err()) {
		if (sp_err_is(&JSONDecodeError)) {
			const char *message = sp_err_msg();

			sp_err_clear();

			return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "malformed checkpoint metadata: %s",
					message));
		}

		return NULL;
	}

	checkpoint = checkpoint_from_val(raw);

	if (!checkpoint)
		return NULL;

	if (task_id && !sp_streq(checkpoint->task_id, task_id))
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "checkpoint belongs to another task"));

	if (session_id && !sp_streq(checkpoint->session_id, session_id))
		return static_cast<struct checkpoint*>(sp_raise(&CheckpointError, "checkpoint belongs to another session"));

	return checkpoint;
}

/**
 * @brief Whether an existing path is something else than a regular file.
 *
 * @param path  The path.
 * @return true for a link, a directory, a device and the like.
 */

static bool irregular(const char *path)
{
	return sp_fs_is_link(path) || !sp_fs_is_file(path);
}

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
						   const char *target)
{
	struct checkpoint_path *item;
	struct sp_bytes *data;
	struct sp_stat status;
	const char *path, *relative = NULL, *blob_name = NULL;
	bool exists;

	if (require_active(checkpoint) < 0)
		return NULL;

	path = target_of(self, target, &relative);

	if (!path)
		return NULL;

	/*
	 * The first capture is the original: capturing again after an edit would
	 * quietly replace the state rollback restores.
	 */

	if (sp_map_has(checkpoint->paths, relative))
		return static_cast<struct checkpoint_path*>(sp_map_get(checkpoint->paths, relative));

	/*
	 * Only regular files: a symlink or device would make restoring it mean
	 * something other than putting the bytes back.
	 */

	exists = sp_fs_exists(path);

	if (exists && irregular(path))
		return static_cast<struct checkpoint_path*>(sp_raise(&CheckpointError, "only regular workspace files may be captured"));

	/* Blobs are content-addressed: identical files cost one copy between them. */

	if (exists) {
		const char *directory, *blob;

		data = sp_fs_read_bytes(path);

		if (!data)
			return NULL;

		blob_name = sp_cat(digest(data), ".blob", NULL);
		directory = directory_of(self, checkpoint, false);

		if (!directory)
			return NULL;

		blob = sp_path_div(directory, "blobs", blob_name, NULL);

		if (!sp_fs_exists(blob) && atomic_write(blob, data, NULL) < 0)
			return NULL;

		if (sp_fs_stat(path, &status) < 0)
			return NULL;
	}

	item = checkpoint_path_new();
	item->relative_path = relative;
	item->original_exists = exists;
	item->original_hash = exists ? digest(data) : NULL;
	item->blob_name = blob_name;
	item->original_mode = exists ? spv_int(status.mode & 07777) : NULL;
	sp_map_set(checkpoint->paths, relative, item);

	if (save(self, checkpoint) < 0)
		return NULL;

	return item;
}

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
				       const char *action_id, enum mutation_type mutation_type)
{
	struct checkpoint_path *item;
	const char *path, *relative = NULL, *post_hash = NULL;
	bool exists;

	if (require_active(checkpoint) < 0)
		return -1;

	path = target_of(self, target, &relative);

	if (!path)
		return -1;

	item = static_cast<struct checkpoint_path*>(sp_map_get(checkpoint->paths, relative));

	/*
	 * Without a capture there is no original to restore, which is why the
	 * tool layer captures before it writes.
	 */

	if (!item)
		return SP_RAISE_INT(&CheckpointError, "path was not captured before mutation");

	exists = sp_fs_exists(path);

	if (exists && irregular(path))
		return SP_RAISE_INT(&CheckpointError, "mutated path is not a regular file");

	if (exists) {
		struct sp_bytes *data = sp_fs_read_bytes(path);

		if (!data)
			return -1;

		post_hash = digest(data);
	}

	/* Inferred from what the file was and now is, unless the caller knows better. */

	if (mutation_type == MUTATION_TYPE_NONE) {
		if (!item->original_exists && exists)
			mutation_type = MUTATION_TYPE_CREATED;
		else if (item->original_exists && !exists)
			mutation_type = MUTATION_TYPE_DELETED;
		else
			mutation_type = MUTATION_TYPE_MODIFIED;
	}

	item->post_mutation_hash = post_hash;
	item->mutation_type = mutation_type;
	item->action_id = action_id;

	return save(self, checkpoint);
}

/**
 * @brief Closes an active checkpoint: its changes are kept.
 *
 * @param self        The manager.
 * @param checkpoint  An active checkpoint.
 * @return 0 on success; -1 with a pending error on failure.
 * @exception CheckpointError when the checkpoint is not active.
 * @exception OSError when the storage cannot be written.
 */

int checkpoint_manager_finalize(struct checkpoint_manager *self, struct checkpoint *checkpoint)
{
	if (require_active(checkpoint) < 0)
		return -1;

	checkpoint->status = CHECKPOINT_STATUS_FINALIZED;

	return save(self, checkpoint);
}

static struct path_rollback_result *preflight(struct checkpoint_manager *self,
					      const struct checkpoint *checkpoint,
					      const struct checkpoint_path *item);
static struct path_rollback_result *restore(struct checkpoint_manager *self,
					    const struct checkpoint *checkpoint,
					    const struct checkpoint_path *item,
					    struct path_rollback_result *checked);

/**
 * @brief Whether a path result means the path cannot be restored.
 *
 * @param status  The path's status.
 * @return true for a conflict, a missing post-state or an error.
 */

static bool unrestorable(enum path_rollback_status status)
{
	return status == PATH_ROLLBACK_STATUS_CONFLICT || status == PATH_ROLLBACK_STATUS_MISSING ||
	       status == PATH_ROLLBACK_STATUS_ERROR;
}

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
						    bool all_or_nothing)
{
	struct sp_vec *mutated = sp_vec_new();
	struct sp_vec *checks = sp_vec_new();
	struct rollback_result *result = rollback_result_new();
	struct sp_vec *captured = sp_map_values(checkpoint->paths);
	bool conflicts = false, all_back = true, any_conflict = false;
	struct checkpoint_path *item;
	size_t i;

	/*
	 * A finalized or already rolled-back checkpoint has nothing to undo. A
	 * conflicted one may be retried once the operator has looked at it.
	 */

	if (checkpoint->status != CHECKPOINT_STATUS_ACTIVE &&
	    checkpoint->status != CHECKPOINT_STATUS_CONFLICT)
		return static_cast<struct rollback_result*>(sp_raise(&CheckpointError, "checkpoint is not rollback-eligible"));

	/*
	 * Everything is checked before anything is written, so all_or_nothing can
	 * refuse the whole rollback without having half-applied it.
	 */

	for (i = 0; i < captured->len; i++) {
		struct path_rollback_result *checked;

		item = static_cast<struct checkpoint_path*>(captured->items[i]);

		if (item->mutation_type == MUTATION_TYPE_NONE)
			continue;

		checked = preflight(self, checkpoint, item);

		if (!checked)
			return NULL;

		sp_vec_push(mutated, item);
		sp_vec_push(checks, checked);
		conflicts = conflicts || unrestorable(checked->status);
	}

	result->checkpoint_id = checkpoint->checkpoint_id;

	if (conflicts && all_or_nothing) {
		checkpoint->status = CHECKPOINT_STATUS_CONFLICT;

		if (save(self, checkpoint) < 0)
			return NULL;

		result->status = ROLLBACK_STATUS_CONFLICT;
		result->paths = checks;

		return result;
	}

	for (i = 0; i < mutated->len; i++) {
		struct path_rollback_result *checked = static_cast<struct path_rollback_result*>(checks->items[i]);
		struct path_rollback_result *done;

		item = static_cast<struct checkpoint_path*>(mutated->items[i]);

		if (unrestorable(checked->status)) {
			sp_vec_push(result->paths, checked);
			continue;
		}

		done = restore(self, checkpoint, item, checked);

		if (!done) {
			if (!sp_err_is(&OSError) && !sp_err_is(&CheckpointError))
				return NULL;

			done = path_result(item->relative_path, PATH_ROLLBACK_STATUS_ERROR,
					   sp_cpslice(sp_err_msg(), 0, 240));
			sp_err_clear();
		}

		sp_vec_push(result->paths, done);
	}

	/*
	 * Success demands that every path came back; anything less is reported as
	 * the specific way it fell short, never rounded up.
	 */

	for (i = 0; i < result->paths->len; i++) {
		enum path_rollback_status status =
			((struct path_rollback_result *)result->paths->items[i])->status;

		if (status != PATH_ROLLBACK_STATUS_RESTORED &&
		    status != PATH_ROLLBACK_STATUS_REMOVED_CREATED_FILE &&
		    status != PATH_ROLLBACK_STATUS_ALREADY_ORIGINAL)
			all_back = false;

		if (status == PATH_ROLLBACK_STATUS_CONFLICT)
			any_conflict = true;
	}

	if (all_back) {
		result->status = ROLLBACK_STATUS_SUCCESS;
		checkpoint->status = CHECKPOINT_STATUS_ROLLED_BACK;
	} else if (any_conflict) {
		result->status = ROLLBACK_STATUS_CONFLICT;
		checkpoint->status = CHECKPOINT_STATUS_CONFLICT;
	} else {
		result->status = result->paths->len ? ROLLBACK_STATUS_PARTIAL : ROLLBACK_STATUS_FAILED;
	}

	if (save(self, checkpoint) < 0)
		return NULL;

	return result;
}

/**
 * @brief The checkpoint as a dict, for display.
 *
 * @param self        The manager.
 * @param checkpoint  The checkpoint.
 * @return The same dict as checkpoint_to_val().
 */

sp_val *checkpoint_manager_inspect(struct checkpoint_manager *self,
				   const struct checkpoint *checkpoint)
{
	return checkpoint_to_val(checkpoint);
}

static int validate_identity(struct checkpoint_manager *self, const struct checkpoint *checkpoint);

/**
 * @brief Reads a captured original from its blob, checking its reference and hash.
 *
 * @param self        The manager.
 * @param checkpoint  The checkpoint.
 * @param item        The captured path, which existed.
 * @return The original content; NULL with a pending error.
 * @exception CheckpointError when the blob reference or hash is wrong.
 * @exception OSError when the blob cannot be read.
 */

static struct sp_bytes *read_blob(struct checkpoint_manager *self,
				  const struct checkpoint *checkpoint,
				  const struct checkpoint_path *item)
{
	const char *directory;
	struct sp_bytes *payload;

	if (sp_empty(item->blob_name) || !sp_re_fullmatch_p(BLOB, 0, item->blob_name))
		return static_cast<struct sp_bytes*>(sp_raise(&CheckpointError, "invalid checkpoint blob reference"));

	directory = directory_of(self, checkpoint, false);

	if (!directory)
		return NULL;

	payload = sp_fs_read_bytes(sp_path_div(directory, "blobs", item->blob_name, NULL));

	if (!payload)
		return NULL;

	if (!item->original_hash || !sp_streq(digest(payload), item->original_hash))
		return static_cast<struct sp_bytes*>(sp_raise(&CheckpointError, "checkpoint blob hash mismatch"));

	return payload;
}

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
						   const char *relative_path)
{
	const struct checkpoint_path *item;

	if (validate_identity(self, checkpoint) < 0)
		return NULL;

	item = static_cast<const struct checkpoint_path*>(sp_map_get(checkpoint->paths, relative_path));

	if (!item)
		return static_cast<struct sp_bytes*>(sp_raise(&CheckpointError, "path is not captured by checkpoint"));

	if (!item->original_exists)
		return NULL;

	return read_blob(self, checkpoint, item);
}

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
						  const char *relative_path)
{
	const char *path, *resolved = NULL;

	if (validate_identity(self, checkpoint) < 0)
		return NULL;

	if (!sp_map_has(checkpoint->paths, relative_path))
		return static_cast<struct sp_bytes*>(sp_raise(&CheckpointError, "path is not captured by checkpoint"));

	path = target_of(self, relative_path, &resolved);

	if (!path)
		return NULL;

	if (!sp_streq(resolved, relative_path))
		return static_cast<struct sp_bytes*>(sp_raise(&CheckpointError, "checkpoint path mismatch"));

	if (!sp_fs_exists(path))
		return NULL;

	if (irregular(path))
		return static_cast<struct sp_bytes*>(sp_raise(&CheckpointError,
				"current checkpoint target is not a regular file"));

	return sp_fs_read_bytes(path);
}

/**
 * @brief Proves the in-memory checkpoint is the one still on disk.
 *
 * @param self        The manager.
 * @param checkpoint  The checkpoint.
 * @return 0; -1 with a pending error.
 * @exception CheckpointError when the stored checkpoint is missing, malformed,
 *            another task's or session's, or was created at another time.
 */

static int validate_identity(struct checkpoint_manager *self, const struct checkpoint *checkpoint)
{
	struct checkpoint *loaded = checkpoint_manager_load(self, checkpoint->checkpoint_id,
							     checkpoint->task_id,
							     checkpoint->session_id);

	if (!loaded)
		return -1;

	if (!sp_streq(loaded->created_at, checkpoint->created_at))
		return SP_RAISE_INT(&CheckpointError, "checkpoint identity mismatch");

	return 0;
}

/**
 * @brief Decides whether one path can be safely restored, without touching it.
 *
 * A rollback undoes this task's mutation and nothing else: a file that no
 * longer matches what the task left was changed by someone else, and is
 * reported as a conflict rather than overwritten.
 *
 * @param self        The manager.
 * @param checkpoint  The checkpoint.
 * @param item        A mutated path.
 * @return The verdict; NULL with a pending error.
 * @exception OSError when the current file cannot be read.
 */

static struct path_rollback_result *preflight(struct checkpoint_manager *self,
					      const struct checkpoint *checkpoint,
					      const struct checkpoint_path *item)
{
	const char *path, *relative = NULL, *current_hash = NULL;
	bool exists;

	path = target_of(self, item->relative_path, &relative);

	/*
	 * A recorded path that no longer resolves to any root this process owns,
	 * a previous session's scratch above all, is refused rather than guessed
	 * at.
	 */

	if (!path) {
		const char *message;

		if (!sp_err_is(&CheckpointError))
			return NULL;

		message = sp_err_msg();
		sp_err_clear();

		return path_result(item->relative_path, PATH_ROLLBACK_STATUS_CONFLICT,
				   sp_fmt("path no longer resolves: %s", message));
	}

	if (!sp_streq(relative, item->relative_path))
		return path_result(relative, PATH_ROLLBACK_STATUS_CONFLICT, "path identity changed");

	if (sp_fs_is_link(path))
		return path_result(relative, PATH_ROLLBACK_STATUS_CONFLICT,
				   "target became a symlink");

	exists = sp_fs_exists(path);

	if (exists && sp_fs_is_file(path)) {
		struct sp_bytes *data = sp_fs_read_bytes(path);

		if (!data)
			return NULL;

		current_hash = digest(data);
	}

	/*
	 * Already back where it started, by either route: the file matches its
	 * original, or it never existed and still does not.
	 */

	if (item->original_exists && sp_streq(current_hash, item->original_hash))
		return path_result(relative, PATH_ROLLBACK_STATUS_ALREADY_ORIGINAL, NULL);

	if (!item->original_exists && !exists)
		return path_result(relative, PATH_ROLLBACK_STATUS_ALREADY_ORIGINAL, NULL);

	/* The task deleted it and it is still gone: restorable, not missing. */

	if (item->mutation_type == MUTATION_TYPE_DELETED && item->original_exists && !exists &&
	    !item->post_mutation_hash)
		return path_result(relative, PATH_ROLLBACK_STATUS_RESTORED, NULL);

	if (!exists)
		return path_result(relative, PATH_ROLLBACK_STATUS_MISSING,
				   "task-owned post-state is missing");

	if (!sp_fs_is_file(path) || !sp_streq(current_hash, item->post_mutation_hash))
		return path_result(relative, PATH_ROLLBACK_STATUS_CONFLICT,
				   "current file differs from task-owned post-state");

	return path_result(relative, PATH_ROLLBACK_STATUS_RESTORED, NULL);
}

/**
 * @brief Puts one path back as it was captured.
 *
 * @param self        The manager.
 * @param checkpoint  The checkpoint.
 * @param item        The mutated path.
 * @param checked     Its preflight verdict.
 * @return What was done; NULL with a pending error.
 * @exception CheckpointError when the path no longer resolves or the blob is wrong.
 * @exception OSError when the file cannot be removed or written.
 */

static struct path_rollback_result *restore(struct checkpoint_manager *self,
					    const struct checkpoint *checkpoint,
					    const struct checkpoint_path *item,
					    struct path_rollback_result *checked)
{
	const char *relative = NULL;
	const char *path = target_of(self, item->relative_path, &relative);
	struct sp_bytes *data;

	if (!path)
		return NULL;

	if (checked->status == PATH_ROLLBACK_STATUS_ALREADY_ORIGINAL)
		return checked;

	if (!item->original_exists) {
		if (sp_fs_unlink(path, false) < 0)
			return NULL;

		return path_result(item->relative_path, PATH_ROLLBACK_STATUS_REMOVED_CREATED_FILE,
				   NULL);
	}

	data = read_blob(self, checkpoint, item);

	if (!data)
		return NULL;

	if (atomic_write(path, data, item->original_mode) < 0)
		return NULL;

	return path_result(item->relative_path, PATH_ROLLBACK_STATUS_RESTORED, NULL);
}

/**
 * @brief The writable root containing a path; the primary workspace wins ties.
 *
 * The session's own private /tmp is a writable root too, consulted live:
 * the scratch belongs to the running session only, and a path captured by a
 * previous one resolves against no root.
 *
 * @param self     The manager.
 * @param lexical  Absolute, lexically normalised path.
 * @return The root; NULL with a pending error.
 * @exception CheckpointError when the path lies under no writable root.
 */

static const char *root_for(struct checkpoint_manager *self, const char *lexical)
{
	const char *scratch;
	size_t i;

	if (sp_path_is_relative_to(lexical, self->workspace))
		return self->workspace;

	for (i = 0; i < self->extra_roots->len; i++) {
		if (sp_path_is_relative_to(lexical, self->extra_roots->items[i]))
			return self->extra_roots->items[i];
	}

	scratch = session_scratch_directory(false);

	if (scratch && sp_path_is_relative_to(lexical, scratch))
		return scratch;

	return static_cast<const char*>(sp_raise(&CheckpointError, "checkpoint target escapes workspace"));
}

/**
 * @brief Resolves a mutation target to its path and its key.
 *
 * The key is relative for the primary workspace and absolute for any other
 * root: there is no single base the two share, and a stored key goes through
 * this same function again on rollback.
 *
 * @param self      The manager.
 * @param target    The target, absolute or relative to the workspace.
 * @param relative  Receives the key.
 * @return The resolved path; NULL with a pending error.
 * @exception CheckpointError when the target escapes the writable roots,
 *            crosses a symlink, lies in the checkpoint storage, or is a root.
 */

static const char *target_of(struct checkpoint_manager *self, const char *target,
			     const char **relative)
{
	const char *candidate, *lexical, *root, *probe, *resolved, *key;

	candidate = sp_path_isabs(target) ? sp_path_pure(target)
					  : sp_path_div(self->workspace, target, NULL);

	/*
	 * Lexical, not resolved: the containing root is decided from the path as
	 * written, before any symlink could redirect it elsewhere.
	 */

	lexical = sp_path_abspath(candidate);

	if (!lexical)
		return NULL;

	root = root_for(self, lexical);

	if (!root)
		return NULL;

	/*
	 * No component between the target and its root may be a symlink, or a
	 * capture could be made to read, and a rollback to write, outside it.
	 */

	for (probe = lexical; !sp_streq(probe, root); probe = sp_path_parent(probe)) {
		if (sp_fs_is_link(probe))
			return static_cast<const char*>(sp_raise(&CheckpointError, "checkpoint target uses a symlink"));
	}

	resolved = sp_path_resolve(candidate, false);

	if (!resolved)
		return NULL;

	/*
	 * The checkpoint store holds the originals; letting a task mutate it would
	 * let a task destroy its own means of being undone.
	 */

	if (sp_path_is_relative_to(resolved, self->storage_root))
		return static_cast<const char*>(sp_raise(&CheckpointError, "checkpoint storage is not a mutation target"));

	if (!sp_path_is_relative_to(resolved, root))
		return static_cast<const char*>(sp_raise(&CheckpointError, "checkpoint target escapes workspace"));

	key = sp_path_relative_to(resolved, root);

	if (!key)
		return NULL;

	if (sp_streq(key, "") || sp_streq(key, ".") || sp_startswith(key, "../"))
		return static_cast<const char*>(sp_raise(&CheckpointError, "invalid checkpoint target"));

	*relative = sp_streq(root, self->workspace) ? key : resolved;

	return resolved;
}

/**
 * @brief The directory of a checkpoint in the storage.
 *
 * @param self        The manager.
 * @param checkpoint  The checkpoint.
 * @param create      Create it, private, and fail when it exists.
 * @return The directory; NULL with a pending error.
 * @exception CheckpointError when an identifier of the checkpoint is invalid.
 * @exception FileExistsError, OSError when it cannot be created.
 */

static const char *directory_of(struct checkpoint_manager *self,
				const struct checkpoint *checkpoint, bool create)
{
	const char *directory;

	if (validate_id_str(checkpoint->session_id, "session_id") < 0 ||
	    validate_id_str(checkpoint->checkpoint_id, "checkpoint_id") < 0)
		return NULL;

	directory = sp_path_div(self->storage_root, checkpoint->session_id,
				checkpoint->checkpoint_id, NULL);

	if (create) {
		if (sp_fs_mkdir(directory, 0700, true, false) < 0 ||
		    sp_fs_chmod(sp_path_parent(directory), 0700) < 0 ||
		    sp_fs_chmod(directory, 0700) < 0)
			return NULL;
	}

	return directory;
}

/**
 * @brief Stores a checkpoint's metadata.
 *
 * @param self        The manager.
 * @param checkpoint  The checkpoint.
 * @return 0; -1 with a pending error.
 * @exception CheckpointError when an identifier of the checkpoint is invalid.
 * @exception OSError when the metadata cannot be written.
 */

static int save(struct checkpoint_manager *self, const struct checkpoint *checkpoint)
{
	const char *directory = directory_of(self, checkpoint, false);
	char *text;
	struct sp_bytes data;

	if (!directory)
		return -1;

	text = sp_json_dumps_ex(checkpoint_to_val(checkpoint), SP_JSON_SORT_KEYS, -1);
	data.data = (const uint8_t *)text;
	data.len = strlen(text);

	return atomic_write(sp_path_div(directory, "metadata.json", NULL), &data, NULL);
}

/**
 * @brief Replaces a file's content in one step, flushed to disk.
 *
 * @param path  The file.
 * @param data  Its new content.
 * @param mode  Its permission bits, an int; NULL for 0600.
 * @return 0; -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

static int atomic_write(const char *path, const struct sp_bytes *data, const sp_val *mode)
{
	const char *parent = sp_path_parent(path);
	struct sp_err_state *pending;
	char *temporary = NULL;
	int fd, rc = -1;

	if (sp_fs_mkdir(parent, 0700, true, true) < 0)
		return -1;

	fd = sp_fs_mkstemp("checkpoint-", NULL, parent, &temporary);

	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, data->data, data->len) < 0 || sp_fd_fsync(fd) < 0) {
		sp_fd_close(fd);
		goto out;
	}

	if (sp_fd_close(fd) < 0)
		goto out;

	if (sp_fs_chmod(temporary, mode ? (int)spv_as_int(mode, 0600) : 0600) < 0)
		goto out;

	rc = sp_fs_replace(temporary, path);

out:
	pending = sp_err_fetch();

	if (sp_fs_exists(temporary) && sp_fs_unlink(temporary, true) < 0)
		return -1;

	sp_err_restore(pending);

	return rc;
}

/**
 * @brief Refuses an operation on a checkpoint that is not active.
 *
 * @param checkpoint  The checkpoint.
 * @return 0; -1 with a pending error.
 * @exception CheckpointError "checkpoint is not active".
 */

static int require_active(const struct checkpoint *checkpoint)
{
	if (checkpoint->status != CHECKPOINT_STATUS_ACTIVE)
		return SP_RAISE_INT(&CheckpointError, "checkpoint is not active");

	return 0;
}
