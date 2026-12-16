/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Small filesystem-backed store for tool results kept out of model context. */

#include <client/state/result_store.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

#define REFERENCE_RE "^result_[0-9a-f]{64}$"

SP_EXC_DEFINE(ResultStoreError, ValueError);

static char *store_path(const ResultStore *self, const char *reference,
			const char *suffix);
static int atomic_write(const char *path, const void *content, size_t len);
static sp_val *json_safe(const sp_val *value);

/**
 * @brief Creates a reference.
 *
 * @param reference   Identifier of the stored result.
 * @param byte_count  Size of the stored bytes.
 * @param sha256      Hexadecimal digest of the stored bytes.
 * @param task_id     Owning task, or NULL.
 * @return The reference.
 */

ResultReference *ResultReference::create(const char *reference, int64_t byte_count,
						 const char *sha256, const char *task_id)
{
	ResultReference *self = SP_NEW(ResultReference);

	self->reference = reference;
	self->byte_count = byte_count;
	self->sha256 = sha256;
	self->task_id = task_id;

	return self;
}

/**
 * @brief Opens a store, creating its directory when missing.
 *
 * @param root  Directory of the store.
 * @return The store; NULL with a pending error.
 * @exception OSError when the directory cannot be created.
 */

ResultStore *ResultStore::create(const char *root)
{
	ResultStore *self;
	char *resolved = sp_path_resolve(root, false);

	if (!resolved)
		return NULL;

	if (sp_fs_mkdir(resolved, 0777, true, true) < 0)
		return NULL;

	self = SP_NEW(ResultStore);
	self->root = resolved;

	return self;
}

/**
 * @brief Stores a byte string and its metadata.
 *
 * The reference is content-addressed, so storing the same output twice
 * costs nothing; the task id is mixed in so two tasks producing identical
 * output still get references of their own. Both files are written
 * atomically.
 *
 * @param content   The bytes to keep.
 * @param task_id   Owning task, or NULL.
 * @param metadata  A dict kept beside the result, or NULL for none; a value
 *                  that is not JSON keeps a bounded description.
 * @return The reference; NULL with a pending error.
 * @exception OSError when a file cannot be written.
 */

ResultReference *ResultStore::put(struct sp_bytes content, const char *task_id,
					  const sp_val *metadata)
{
	Hash *hash = Hash::create(SP_HASH_SHA256);
	sp_val *record = spv_dict();
	const char *reference, *sha256, *path, *text;

	/*
	 * The reference is content-addressed, so storing the same output
	 * twice costs nothing. The task id is mixed in so two tasks producing
	 * identical output still get references of their own.
	 */

	hash->update_str(task_id);
	Hash::update(hash, "", 1);
	Hash::update(hash, content.data, content.len);
	reference = sp_cat("result_", hash->hexdigest(), NULL);
	sha256 = sp_sha256_hex_bytes(content.data, content.len);

	spv_set_int(record, "schema_version", 1);
	spv_set_str(record, "reference", reference);
	spv_set_str(record, "sha256", sha256);
	spv_set_int(record, "byte_count", (int64_t)content.len);
	spv_set(record, "task_id", spv_str(task_id));
	spv_set(record, "metadata", spv_truthy(metadata) ? json_safe(metadata) : spv_dict());

	path = store_path(this, reference, ".bin");

	if (!path || atomic_write(path, content.data, content.len) < 0)
		return NULL;

	path = store_path(this, reference, ".json");
	text = sp_json_dumps_ex(record, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	if (!path || !text || atomic_write(path, text, strlen(text)) < 0)
		return NULL;

	return ResultReference::create(reference, (int64_t)content.len, sha256, task_id);
}

/**
 * @brief Stores a text as its UTF-8 bytes; see ResultStore::put().
 *
 * @param content   The text to keep.
 * @param task_id   Owning task, or NULL.
 * @param metadata  A dict kept beside the result, or NULL for none.
 * @return The reference; NULL with a pending error.
 * @exception OSError when a file cannot be written.
 */

ResultReference *ResultStore::put_text(const char *content, const char *task_id,
					       const sp_val *metadata)
{
	struct sp_bytes payload = { (const uint8_t *)sp_or(content, ""), 0 };

	payload.len = strlen((const char *)payload.data);

	return this->put(payload, task_id, metadata);
}

/**
 * @brief Reads a stored result back, checking its digest.
 *
 * A caller naming its task may only read results belonging to it or to no
 * task.
 *
 * @param reference  Identifier returned by ResultStore::put().
 * @param task_id    Task of the caller, or NULL to read whatever the owner.
 * @param out        Receives the stored bytes.
 * @return 0, or -1 with a pending error.
 * @exception ResultStoreError for a malformed reference or metadata, a
 *            result of another task, or a digest that no longer matches.
 * @exception KeyError when nothing is stored under the reference.
 */

int ResultStore::get(const char *reference, const char *task_id, struct sp_bytes *out)
{
	sp_val *metadata = this->metadata(reference);
	const sp_val *owner, *recorded;
	struct sp_bytes *payload;
	const char *path;

	if (!metadata)
		return -1;

	/*
	 * A reference is opaque but guessable in principle, so a caller
	 * naming its task may only read results belonging to it or to no task.
	 */

	owner = spv_get(metadata, "task_id");

	if (task_id && owner && !sp_streq(spv_as_str(owner), task_id))
		return SP_RAISE_INT(&ResultStoreError, "result reference belongs to another task");

	path = store_path(this, reference, ".bin");

	if (!path)
		return -1;

	payload = sp_fs_read_bytes(path);

	if (!payload) {
		if (!sp_err_is(&FileNotFoundError))
			return -1;

		sp_err_clear();

		return SP_RAISE_INT(&KeyError, "%s", sp_repr(reference));
	}

	/*
	 * The stored bytes are hashed again on every read: a result cited as
	 * evidence must be the result that was actually produced.
	 */

	if (!spv_has(metadata, "sha256"))
		return SP_RAISE_INT(&KeyError, "'sha256'");

	recorded = spv_get(metadata, "sha256");

	if (!sp_streq(sp_sha256_hex_bytes(payload->data, payload->len), spv_as_str(recorded)))
		return SP_RAISE_INT(&ResultStoreError, "stored result checksum mismatch");

	*out = *payload;

	return 0;
}

/**
 * @brief Reads a stored result as text; invalid UTF-8 becomes U+FFFD.
 *
 * @param reference  Identifier returned by ResultStore::put().
 * @param task_id    Task of the caller, or NULL to read whatever the owner.
 * @return The text; NULL with a pending error.
 * @exception ResultStoreError, KeyError as ResultStore::get().
 */

char *ResultStore::get_text(const char *reference, const char *task_id)
{
	struct sp_bytes payload;

	if (this->get(reference, task_id, &payload) < 0)
		return NULL;

	return sp_utf8_replace((const char *)payload.data, payload.len);
}

/**
 * @brief Reads the sidecar record of a stored result.
 *
 * @param reference  Identifier returned by ResultStore::put().
 * @return The record (schema_version, reference, sha256, byte_count, task_id,
 *         metadata); NULL with a pending error.
 * @exception ResultStoreError for a malformed reference or record.
 * @exception KeyError when nothing is stored under the reference.
 */

sp_val *ResultStore::metadata(const char *reference)
{
	const char *path = store_path(this, reference, ".json");
	const char *text;
	sp_val *data;

	if (!path)
		return NULL;

	text = sp_fs_read_text(path);

	if (!text) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(reference)));
		}

		if (sp_err_is(&OSError)) {
			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&ResultStoreError, "malformed result metadata"));
		}

		return NULL;
	}

	data = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&JSONDecodeError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&ResultStoreError, "malformed result metadata"));
	}

	if (!spv_is_dict(data) || !sp_streq(spv_as_str(spv_get(data, "reference")), reference))
		return static_cast<sp_val*>(sp_raise(&ResultStoreError, "malformed result metadata"));

	return data;
}

/**
 * @brief Tells whether both files of a result are present.
 *
 * @param reference  Identifier to look for; a malformed one is simply absent.
 * @return true when the bytes and the record both exist.
 */

bool ResultStore::exists(const char *reference)
{
	const char *bin = store_path(this, reference, ".bin");
	const char *json = bin ? store_path(this, reference, ".json") : NULL;

	if (!bin || !json) {
		if (sp_err_is(&ResultStoreError))
			sp_err_clear();

		return false;
	}

	return sp_fs_is_file(bin) && sp_fs_is_file(json);
}

/**
 * @brief The file a reference names, refusing anything that is not one.
 *
 * @param self       The store.
 * @param reference  Identifier of a stored result.
 * @param suffix     ".bin" or ".json".
 * @return The resolved path; NULL with a pending error.
 * @exception ResultStoreError for a malformed reference, or one that
 *            resolves outside the store.
 */

static char *store_path(const ResultStore *self, const char *reference,
			const char *suffix)
{
	char *path;

	if (!reference || !Re::fullmatch_p(REFERENCE_RE, 0, reference))
		return static_cast<char*>(sp_raise(&ResultStoreError, "malformed result reference"));

	/*
	 * The pattern already excludes separators, but the resolved path is
	 * confined to the store as well.
	 */

	path = sp_path_resolve(sp_path_div(self->root, sp_cat(reference, suffix, NULL), NULL),
			       false);

	if (!path)
		return NULL;

	if (!sp_streq(sp_path_parent(path), self->root))
		return static_cast<char*>(sp_raise(&ResultStoreError, "result reference escapes store"));

	return path;
}

/**
 * @brief Replaces a file by new content, all or nothing.
 *
 * @param path     Destination.
 * @param content  The bytes to write.
 * @param len      Number of bytes.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

static int atomic_write(const char *path, const void *content, size_t len)
{
	struct sp_atomic_opts opts = { .prefix = ".result-" };

	return sp_fs_write_atomic(path, content, len, &opts);
}

/**
 * @brief Coerces metadata to JSON; anything else keeps a bounded description.
 *
 * @param value  Any value, NULL included.
 * @return A value made of None, bools, numbers, strings, lists and dicts.
 */

static sp_val *json_safe(const sp_val *value)
{
	const char *key;
	sp_val *item, *result;

	switch (spv_kind(value)) {
	case SPV_NONE:
		return NULL;
	case SPV_BOOL:
	case SPV_INT:
	case SPV_FLOAT:
	case SPV_STR:
		return spv_copy(value);
	case SPV_DICT:
		result = spv_dict();

		SPV_DICT_FOREACH(value, key, item)
			spv_set(result, key, json_safe(item));

		return result;
	case SPV_LIST:
		result = spv_list();

		SPV_LIST_FOREACH(value, item)
			spv_append(result, json_safe(item));

		return result;
	default:
		return spv_str(sp_cpslice(spv_repr(value), 0, 240));
	}
}
