/* SPDX-License-Identifier: Apache-2.0 */
/* Crash-safe local filesystem storage for canonical training episodes. */

#include <client/training/training_store.h>

#include <fcntl.h>
#include <sys/file.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/training/training_data.h>

SP_EXC_DEFINE(TrainingStoreError, RuntimeError);

#define SAFE_ID "[A-Za-z0-9][A-Za-z0-9_-]{0,127}\\Z"

/**
 * @brief Opens a store, creating its directories with owner-only access.
 *
 * @param root  Directory of the store; resolved to an absolute path.
 * @return The store; NULL with a pending error on failure.
 * @exception OSError when a directory cannot be created or restricted.
 */

struct training_store *training_store_new(const char *root)
{
	struct training_store *self = SP_NEW(struct training_store);
	const char *directories[4];
	size_t i;

	self->root = sp_path_resolve(root, false);

	if (!self->root)
		return NULL;

	self->episodes = sp_path_div(self->root, "episodes", NULL);
	self->drafts = sp_path_div(self->root, "drafts", NULL);
	self->manifests = sp_path_div(self->root, "manifests", NULL);

	directories[0] = self->root;
	directories[1] = self->episodes;
	directories[2] = self->drafts;
	directories[3] = self->manifests;

	for (i = 0; i < SP_ARRAY_LEN(directories); i++) {
		if (sp_fs_mkdir(directories[i], 0700, true, true) < 0)
			return NULL;

		if (sp_fs_chmod(directories[i], 0700) < 0)
			return NULL;
	}

	return self;
}

/**
 * @brief Refuses anything that is not a safe episode identifier.
 *
 * @param episode_id  Candidate; may be NULL.
 * @return episode_id itself; NULL with a pending error when it is unsafe.
 * @exception TrainingStoreError when the identifier has another shape.
 */

static const char *validate_id(const char *episode_id)
{
	if (!episode_id || !sp_re_fullmatch_p(SAFE_ID, 0, episode_id))
		return static_cast<const char*>(sp_raise(&TrainingStoreError, "unsafe episode id"));

	return episode_id;
}

/**
 * @brief Gives the file an episode identifier names, confined to its directory.
 *
 * @param directory   One of the store's directories.
 * @param episode_id  Identifier of the episode.
 * @param suffix      File extension, dot included.
 * @return The resolved path; NULL with a pending error on failure.
 * @exception TrainingStoreError when the identifier is unsafe or the path
 *            would leave the directory.
 */

static char *store_path(const char *directory, const char *episode_id, const char *suffix)
{
	char *path;
	char *resolved_directory;

	if (!validate_id(episode_id))
		return NULL;

	path = sp_path_resolve(sp_path_div(directory, sp_cat(episode_id, suffix, NULL), NULL),
			       false);

	if (!path)
		return NULL;

	resolved_directory = sp_path_resolve(directory, false);

	if (!resolved_directory)
		return NULL;

	if (strcmp(sp_path_parent(path), resolved_directory) != 0)
		return static_cast<char*>(sp_raise(&TrainingStoreError, "episode path escaped training store"));

	return path;
}

/**
 * @brief Serialises a value as one canonical JSON line.
 *
 * @param value  Value to write.
 * @return Compact JSON with sorted keys, non-ASCII characters kept, and a newline.
 */

static char *serialize(const sp_val *value)
{
	return sp_cat(sp_json_dumps_ex(value,
				       SP_JSON_UNICODE | SP_JSON_SORT_KEYS | SP_JSON_COMPACT, -1),
		      "\n", NULL);
}

/**
 * @brief Replaces a file by new content, durably.
 *
 * The directory is flushed too: without it the rename itself can be lost in a
 * crash, leaving the episode written but not present.
 *
 * @param path     Destination.
 * @param content  Text to write.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception OSError from any step.
 */

static int atomic_write(const char *path, const char *content)
{
	struct sp_atomic_opts opts = { .prefix = ".tmp-", .mode = 0600, .sync_dir = true };

	return sp_fs_write_atomic(path, content, strlen(content), &opts);
}

/**
 * @brief Writes the draft of an episode still being recorded, atomically.
 *
 * @param self        Store.
 * @param episode_id  Identifier of the episode.
 * @param payload     Draft content, a dict.
 * @return Path of the draft file; NULL with a pending error on failure.
 * @exception TrainingStoreError when the identifier is unsafe.
 * @exception OSError when the file cannot be written.
 */

const char *training_store_save_draft(struct training_store *self, const char *episode_id,
				      const sp_val *payload)
{
	char *path = store_path(self->drafts, episode_id, ".json");

	if (!path)
		return NULL;

	if (atomic_write(path, serialize(payload)) < 0)
		return NULL;

	return path;
}

/**
 * @brief Removes an episode's draft; a missing draft is not an error.
 *
 * @param self        Store.
 * @param episode_id  Identifier of the episode.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception TrainingStoreError when the identifier is unsafe.
 * @exception OSError when the file cannot be removed.
 */

int training_store_discard_draft(struct training_store *self, const char *episode_id)
{
	char *path = store_path(self->drafts, episode_id, ".json");

	if (!path)
		return -1;

	return sp_fs_unlink(path, true);
}

/**
 * @brief Reads back an episode's draft.
 *
 * NULL is also the answer when no draft exists: test sp_err() to tell.
 *
 * @param self        Store.
 * @param episode_id  Identifier of the episode.
 * @return The draft dict, or NULL when there is none or on failure.
 * @exception TrainingStoreError when the identifier is unsafe, or the draft is
 *            unreadable, not valid JSON or not a version 1 draft.
 */

sp_val *training_store_load_draft(struct training_store *self, const char *episode_id)
{
	char *path = store_path(self->drafts, episode_id, ".json");
	char *text;
	sp_val *value = NULL;

	if (!path)
		return NULL;

	text = sp_fs_read_text(path);

	if (text)
		value = sp_json_loads(text);

	if (sp_err()) {
		char *message;

		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return NULL;
		}

		if (!sp_err_is(&OSError) && !sp_err_is(&JSONDecodeError))
			return NULL;

		message = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&TrainingStoreError, "could not load training draft: %s", message));
	}

	if (!spv_is_dict(value) || !spv_eq(spv_get(value, "schema_version"), spv_int(1)))
		return static_cast<sp_val*>(sp_raise(&TrainingStoreError, "malformed training draft"));

	return value;
}

/**
 * @brief Names the kind of a value the way an attribute error reports it.
 *
 * @param value  Any value.
 * @return The type name.
 */

static const char *kind_name(const sp_val *value)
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
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Reads a key of a journal entry that must be an object.
 *
 * @param item   Parsed line.
 * @param key    Key to read.
 * @param value  Receives the value, NULL when the key is absent.
 * @return 0 on success, -1 with a pending error when item is not a dict.
 * @exception AttributeError when the line holds something else than an object.
 */

static int entry_get(const sp_val *item, const char *key, sp_val **value)
{
	if (!spv_is_dict(item))
		return SP_RAISE_INT(&AttributeError, "'%s' object has no attribute 'get'",
				    kind_name(item));

	*value = spv_get(item, key);

	return 0;
}

/**
 * @brief Takes the store lock, waiting for any other writer.
 *
 * @param self  Store.
 * @return The lock descriptor, or -1 with a pending error.
 * @exception OSError when the lock file cannot be opened or locked.
 */

static int store_lock(struct training_store *self)
{
	int lock = sp_fd_open(sp_path_div(self->manifests, ".store.lock", NULL),
			      O_RDWR | O_CREAT, 0600);

	if (lock < 0)
		return -1;

	if (sp_fd_flock(lock, LOCK_EX) < 0) {
		struct sp_err_state *state = sp_err_fetch();

		sp_fd_close(lock);
		sp_err_restore(state);

		return -1;
	}

	return lock;
}

/**
 * @brief Releases the store lock, keeping any pending error pending.
 *
 * @param lock  Descriptor returned by store_lock().
 */

static void store_unlock(int lock)
{
	struct sp_err_state *state = sp_err_fetch();

	sp_fd_flock(lock, LOCK_UN);
	sp_fd_close(lock);
	sp_err_clear();
	sp_err_restore(state);
}

/**
 * @brief Appends bytes to a file and flushes them to disk.
 *
 * @param path  File, created when missing.
 * @param mode  Permission bits of a created file.
 * @param text  Text to append.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception OSError from open(), write() or fsync().
 */

static int append_durably(const char *path, int mode, const char *text)
{
	int descriptor = sp_fd_open(path, O_WRONLY | O_CREAT | O_APPEND, mode);
	struct sp_err_state *state;
	int rc = 0;

	if (descriptor < 0)
		return -1;

	if (sp_fd_write_all(descriptor, text, strlen(text)) < 0 || sp_fd_fsync(descriptor) < 0)
		rc = -1;

	state = sp_err_fetch();
	sp_fd_close(descriptor);
	sp_err_clear();
	sp_err_restore(state);

	return rc;
}

/**
 * @brief Writes the episode files and its manifest entry; the store lock is held.
 *
 * @param self           Store.
 * @param episode        Episode being saved.
 * @param path           Episode file.
 * @param checksum_path  Checksum sidecar.
 * @param content        Serialised episode.
 * @param checksum       SHA-256 of content.
 * @param metadata       Manifest entry.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception TrainingStoreError when the identifier already holds other content.
 * @exception OSError on a filesystem failure.
 */

static int save_locked(struct training_store *self, const struct training_episode *episode,
		       const char *path, const char *checksum_path, const char *content,
		       const char *checksum, const sp_val *metadata)
{
	char *manifest = sp_path_div(self->manifests, "episodes.jsonl", NULL);
	char *checksum_line = sp_cat(checksum, "\n", NULL);
	bool indexed = false;

	/*
	 * Episodes are immutable: re-saving identical content is a no-op, while
	 * the same id with different content is a bug worth raising.
	 */

	if (sp_fs_exists(path)) {
		struct sp_bytes *existing = sp_fs_read_bytes(path);

		if (!existing)
			return -1;

		if (strcmp(sp_sha256_hex_bytes(existing->data, existing->len), checksum) != 0)
			return SP_RAISE_INT(&TrainingStoreError,
					    "immutable episode already exists with other content");

		if (!sp_fs_exists(checksum_path) && atomic_write(checksum_path, checksum_line) < 0)
			return -1;
	} else {
		if (atomic_write(path, content) < 0)
			return -1;

		if (atomic_write(checksum_path, checksum_line) < 0)
			return -1;
	}

	/*
	 * The manifest is an append-only index that a crash may have left
	 * without its entry, so it is scanned before appending.
	 */

	if (sp_fs_exists(manifest)) {
		struct sp_strv *lines = sp_fs_read_lines(manifest, true);
		size_t i;

		if (!lines)
			return -1;

		for (i = 0; i < lines->len; i++) {
			sp_val *item = sp_json_loads(lines->items[i]);
			sp_val *found = NULL;

			if (sp_err()) {
				if (!sp_err_is(&JSONDecodeError))
					return -1;

				sp_err_clear();
				continue;
			}

			if (entry_get(item, "episode_id", &found) < 0)
				return -1;

			if (spv_is_str(found) && strcmp(found->u.s, episode->episode_id) == 0) {
				indexed = true;
				break;
			}
		}
	}

	if (!indexed && append_durably(manifest, 0600, serialize(metadata)) < 0)
		return -1;

	return 0;
}

/**
 * @brief Writes an episode once, immutably, and indexes it exactly once.
 *
 * Saving identical content again changes nothing; the same identifier with
 * other content is refused. Concurrent writers are serialised by a lock file.
 *
 * @param self     Store.
 * @param episode  Episode to seal.
 * @return Path of the episode file; NULL with a pending error on failure.
 * @exception TrainingStoreError when the identifier is unsafe or an episode
 *            with this identifier and other content exists.
 * @exception TrainingDataError when the episode does not survive a round trip.
 * @exception OSError on a filesystem failure.
 */

const char *training_store_save_episode(struct training_store *self,
					const struct training_episode *episode)
{
	char *path;
	char *checksum_path;
	char *content;
	char *checksum;
	sp_val *metadata;
	int lock;
	int rc;

	/*
	 * Round-tripped first: an episode that cannot be read back is refused
	 * before anything is written, not discovered later on load.
	 */

	if (!training_episode_from_val(training_episode_to_val(episode)))
		return NULL;

	path = store_path(self->episodes, episode->episode_id, ".json");

	if (!path)
		return NULL;

	checksum_path = store_path(self->episodes, episode->episode_id, ".sha256");

	if (!checksum_path)
		return NULL;

	content = serialize(training_episode_to_val(episode));
	checksum = sp_sha256_hex(content);
	metadata = spv_dict_of("episode_id", spv_str(episode->episode_id),
			       "task_id", spv_str(episode->task_id),
			       "timestamp", spv_str(episode->timestamp),
			       "checksum", spv_str(checksum),
			       "eligibility", spv_get(episode->training_metadata, "eligibility"),
			       NULL);

	/*
	 * The lock covers both the episode file and the manifest append, so
	 * concurrent writers cannot interleave and double-index an episode.
	 */

	lock = store_lock(self);

	if (lock < 0)
		return NULL;

	rc = save_locked(self, episode, path, checksum_path, content, checksum, metadata);
	store_unlock(lock);

	return rc < 0 ? NULL : path;
}

/**
 * @brief Tells whether a sealed episode exists.
 *
 * false is also returned on failure: test sp_err() to tell.
 *
 * @param self        Store.
 * @param episode_id  Identifier of the episode.
 * @return true when the episode file is there.
 * @exception TrainingStoreError when the identifier is unsafe.
 */

bool training_store_exists(struct training_store *self, const char *episode_id)
{
	char *path = store_path(self->episodes, episode_id, ".json");

	if (!path)
		return false;

	return sp_fs_is_file(path);
}

/**
 * @brief Reads and verifies an episode; errors are left as the readers raised them.
 *
 * @param path           Episode file.
 * @param checksum_path  Checksum sidecar.
 * @return The episode; NULL with a pending error on failure.
 */

static struct training_episode *load_verified(const char *path, const char *checksum_path)
{
	struct sp_bytes *content = sp_fs_read_bytes(path);
	char *expected;
	sp_val *raw;

	if (!content)
		return NULL;

	expected = sp_fs_read_text(checksum_path);

	if (!expected)
		return NULL;

	if (strcmp(sp_sha256_hex_bytes(content->data, content->len), sp_strip(expected)) != 0)
		return static_cast<struct training_episode*>(sp_raise(&TrainingStoreError, "training episode checksum mismatch"));

	raw = sp_json_loads((const char *)content->data);

	if (sp_err())
		return NULL;

	return training_episode_from_val(raw);
}

/**
 * @brief Loads a sealed episode after verifying its checksum sidecar.
 *
 * @param self        Store.
 * @param episode_id  Identifier of the episode.
 * @return The episode; NULL with a pending error on failure.
 * @exception TrainingStoreError when the identifier is unsafe, the checksum
 *            disagrees, or the file is missing, unreadable or malformed.
 */

struct training_episode *training_store_load_episode(struct training_store *self,
						     const char *episode_id)
{
	char *path = store_path(self->episodes, episode_id, ".json");
	char *checksum_path;
	struct training_episode *episode;
	char *message;

	if (!path)
		return NULL;

	checksum_path = store_path(self->episodes, episode_id, ".sha256");

	if (!checksum_path)
		return NULL;

	/*
	 * The sidecar checksum is verified on every load: a training episode
	 * is evidence, and silently reading a corrupted one is worse than failing.
	 */

	episode = load_verified(path, checksum_path);

	if (episode)
		return episode;

	if (!sp_err_is(&OSError) && !sp_err_is(&JSONDecodeError) && !sp_err_is(&TrainingDataError))
		return NULL;

	message = sp_strdup(sp_err_msg());
	sp_err_clear();

	return static_cast<struct training_episode*>(sp_raise(&TrainingStoreError, "could not load training episode: %s", message));
}

/**
 * @brief Appends a dated entry to one of the operator journals.
 *
 * @param self        Store.
 * @param episode_id  Episode the entry is about; only validated here.
 * @param name        Journal file name inside the manifests directory.
 * @param entry       Entry, a dict; it receives the time under "at".
 * @return 0 on success, -1 with a pending error on failure.
 * @exception TrainingStoreError when the identifier is unsafe.
 * @exception OSError when the journal cannot be written.
 */

static int append_entry(struct training_store *self, const char *episode_id, const char *name,
			sp_val *entry)
{
	char *at;
	char *line;
	int lock;
	int rc;

	if (!store_path(self->episodes, episode_id, ".json"))
		return -1;

	at = sp_datetime_now_iso(true, "seconds");

	if (!at)
		return -1;

	spv_set_str(entry, "at", at);
	line = sp_cat(sp_json_dumps_ex(entry, SP_JSON_SORT_KEYS | SP_JSON_UNICODE, -1), "\n",
		      NULL);

	lock = store_lock(self);

	if (lock < 0)
		return -1;

	rc = append_durably(sp_path_div(self->manifests, name, NULL), 0666, line);
	store_unlock(lock);

	return rc;
}

/**
 * @brief Reads the object entries of one of the operator journals, in order.
 *
 * A line that is not JSON, or not an object, is skipped.
 *
 * @param self  Store.
 * @param name  Journal file name inside the manifests directory.
 * @return Vector of sp_val * dicts; NULL with a pending error on failure.
 * @exception OSError when the journal cannot be read.
 */

static struct sp_vec *journal(struct training_store *self, const char *name)
{
	char *path = sp_path_div(self->manifests, name, NULL);
	struct sp_vec *entries = sp_vec_new();
	struct sp_strv *lines;
	size_t i;

	if (!sp_fs_exists(path))
		return entries;

	lines = sp_fs_read_lines(path, true);

	if (!lines)
		return NULL;

	for (i = 0; i < lines->len; i++) {
		sp_val *item = sp_json_loads(lines->items[i]);

		if (sp_err()) {
			if (!sp_err_is(&JSONDecodeError))
				return NULL;

			sp_err_clear();
			continue;
		}

		if (spv_is_dict(item))
			sp_vec_push(entries, item);
	}

	return entries;
}

/**
 * @brief Appends an operator's verdict on an episode.
 *
 * Episodes are sealed by checksum, so a verdict given after the fact is kept
 * beside them in its own append-only journal.
 *
 * @param self        Store.
 * @param episode_id  Identifier of the episode.
 * @param verdict     "good" or "bad".
 * @return 0 on success, -1 with a pending error on failure.
 * @exception TrainingStoreError when the verdict is unknown or the identifier unsafe.
 * @exception OSError when the journal cannot be written.
 */

int training_store_record_verdict(struct training_store *self, const char *episode_id,
				  const char *verdict)
{
	if (!sp_streq(verdict, "good") && !sp_streq(verdict, "bad"))
		return SP_RAISE_INT(&TrainingStoreError, "unknown verdict: %s",
				    verdict ? verdict : "None");

	return append_entry(self, episode_id, "operator-verdicts.jsonl",
			    spv_dict_of("episode_id", spv_str(episode_id),
					"verdict", spv_str(verdict), NULL));
}

/**
 * @brief Gives the latest operator verdict on each episode that has one.
 *
 * @param self  Store.
 * @return Map from episode identifier to "good" or "bad" (values are
 *         const char *); NULL with a pending error on failure.
 * @exception OSError when the journal cannot be read.
 */

struct sp_map *training_store_operator_verdicts(struct training_store *self)
{
	struct sp_map *verdicts = sp_map_new();
	struct sp_vec *entries = journal(self, "operator-verdicts.jsonl");
	size_t i;

	if (!entries)
		return NULL;

	for (i = 0; i < entries->len; i++) {
		const sp_val *item = static_cast<const sp_val*>(entries->items[i]);
		const char *verdict = spv_get_str(item, "verdict");

		if (sp_streq(verdict, "good") || sp_streq(verdict, "bad"))
			sp_map_set(verdicts, spv_to_str(spv_get(item, "episode_id")),
				   (void *)verdict);
	}

	return verdicts;
}

/**
 * @brief Appends an operator's corrected answer to an episode.
 *
 * The answer the model gave stays in the sealed episode; the correction goes
 * beside it, and the dataset builders turn the two into a target and a
 * preference pair over the same context.
 *
 * @param self        Store.
 * @param episode_id  Identifier of the episode.
 * @param text        Corrected answer; surrounding whitespace is dropped.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception TrainingStoreError when the text is empty or longer than
 *            TRAINING_STORE_MAX_CORRECTION_CHARS, or the identifier is unsafe.
 * @exception OSError when the journal cannot be written.
 */

int training_store_record_correction(struct training_store *self, const char *episode_id,
				     const char *text)
{
	char *stripped = sp_strip(text);

	if (!stripped[0] || sp_cplen(stripped) > TRAINING_STORE_MAX_CORRECTION_CHARS)
		return SP_RAISE_INT(&TrainingStoreError,
				    "a correction is a non-empty answer of at most %d characters",
				    TRAINING_STORE_MAX_CORRECTION_CHARS);

	return append_entry(self, episode_id, "operator-corrections.jsonl",
			    spv_dict_of("episode_id", spv_str(episode_id),
					"correction", spv_str(stripped), NULL));
}

/**
 * @brief Gives the latest operator correction of each episode that has one.
 *
 * @param self  Store.
 * @return Map from episode identifier to corrected answer (values are
 *         const char *); NULL with a pending error on failure.
 * @exception OSError when the journal cannot be read.
 */

struct sp_map *training_store_operator_corrections(struct training_store *self)
{
	struct sp_map *corrections = sp_map_new();
	struct sp_vec *entries = journal(self, "operator-corrections.jsonl");
	size_t i;

	if (!entries)
		return NULL;

	for (i = 0; i < entries->len; i++) {
		const sp_val *item = static_cast<const sp_val*>(entries->items[i]);
		const char *correction = spv_get_str(item, "correction");

		if (correction && sp_strip(correction)[0])
			sp_map_set(corrections, spv_to_str(spv_get(item, "episode_id")),
				   (void *)correction);
	}

	return corrections;
}

/**
 * @brief Finds the most recently stored episode, of one session when it is named.
 *
 * NULL is also the answer when nothing matches: test sp_err() to tell.
 *
 * @param self        Store.
 * @param session_id  Session to restrict to; NULL for any.
 * @return The episode identifier, or NULL.
 * @exception OSError when the manifest cannot be read.
 */

const char *training_store_latest_episode_id(struct training_store *self, const char *session_id)
{
	struct sp_vec *entries = training_store_iterate_metadata(self, NULL);
	size_t i;

	if (!entries)
		return NULL;

	for (i = entries->len; i-- > 0;) {
		const sp_val *item = static_cast<const sp_val*>(entries->items[i]);
		struct training_episode *episode;
		const char *episode_id;
		sp_val *value = NULL;

		if (entry_get(item, "episode_id", &value) < 0)
			return NULL;

		episode_id = spv_has(item, "episode_id") ? spv_to_str(value) : "";

		if (!session_id)
			return episode_id;

		episode = training_store_load_episode(self, episode_id);

		if (!episode) {
			if (!sp_err_is(&TrainingStoreError))
				return NULL;

			sp_err_clear();
			continue;
		}

		if (sp_streq(episode->session_id, session_id))
			return episode_id;
	}

	return NULL;
}

/**
 * @brief Lists the manifest entries of the stored episodes, in the order they were indexed.
 *
 * A line torn by an interrupted append is skipped.
 *
 * @param self         Store.
 * @param eligibility  Keeps only the entries with this eligibility; NULL keeps all.
 * @return Vector of sp_val * dicts (episode_id, task_id, timestamp, checksum,
 *         eligibility); NULL with a pending error on failure.
 * @exception OSError when the manifest cannot be read.
 */

struct sp_vec *training_store_iterate_metadata(struct training_store *self,
					       const char *eligibility)
{
	char *manifest = sp_path_div(self->manifests, "episodes.jsonl", NULL);
	struct sp_vec *entries = sp_vec_new();
	struct sp_strv *lines;
	size_t i;

	if (!sp_fs_exists(manifest))
		return entries;

	lines = sp_fs_read_lines(manifest, true);

	if (!lines)
		return NULL;

	for (i = 0; i < lines->len; i++) {
		sp_val *item = sp_json_loads(lines->items[i]);
		sp_val *value = NULL;

		/*
		 * A torn final line from an interrupted append is skipped: the
		 * episodes themselves are intact, and the index is rebuildable.
		 */

		if (sp_err()) {
			if (!sp_err_is(&JSONDecodeError))
				return NULL;

			sp_err_clear();
			continue;
		}

		if (eligibility) {
			if (entry_get(item, "eligibility", &value) < 0)
				return NULL;

			if (!spv_is_str(value) || strcmp(value->u.s, eligibility) != 0)
				continue;
		}

		sp_vec_push(entries, item);
	}

	return entries;
}
