/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Small filesystem-backed store for tool results kept out of model context. */

#ifndef STATE_RESULT_STORE_H
#define STATE_RESULT_STORE_H

#include <common/sp.h>

class ResultReference;
class ResultStore;

/**
 * @brief A result cannot be stored or read as asked (a ValueError).
 */

SP_EXC_DECLARE(ResultStoreError);

/**
 * @brief What a caller keeps of a stored result.
 */

class ResultReference {
public:
	const char *reference; /**< "result_" and 64 hexadecimal digits. */
	int64_t byte_count;
	const char *sha256;    /**< Of the stored bytes. */
	const char *task_id;   /**< Task that produced the result, or NULL. */

	/**
	 * @brief Creates a reference.
	 *
	 * @param reference   Identifier of the stored result.
	 * @param byte_count  Size of the stored bytes.
	 * @param sha256      Hexadecimal digest of the stored bytes.
	 * @param task_id     Owning task, or NULL.
	 * @return The reference.
	 */

	static ResultReference *create(const char *reference, int64_t byte_count,
					       const char *sha256, const char *task_id);
};

/**
 * @brief Stores bytes under opaque validated ids with sidecar metadata.
 */

class ResultStore {
public:
	const char *root; /**< Resolved directory of the store. */

	/**
	 * @brief Opens a store, creating its directory when missing.
	 *
	 * @param root  Directory of the store.
	 * @return The store; NULL with a pending error.
	 * @exception OSError when the directory cannot be created.
	 */

	static ResultStore *create(const char *root);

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

	ResultReference *put(struct sp_bytes content, const char *task_id,
				     const sp_val *metadata);

	/**
	 * @brief Stores a text as its UTF-8 bytes; see ResultStore::put().
	 *
	 * @param content   The text to keep.
	 * @param task_id   Owning task, or NULL.
	 * @param metadata  A dict kept beside the result, or NULL for none.
	 * @return The reference; NULL with a pending error.
	 * @exception OSError when a file cannot be written.
	 */

	ResultReference *put_text(const char *content, const char *task_id,
					  const sp_val *metadata);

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

	int get(const char *reference, const char *task_id, struct sp_bytes *out);

	/**
	 * @brief Reads a stored result as text; invalid UTF-8 becomes U+FFFD.
	 *
	 * @param reference  Identifier returned by ResultStore::put().
	 * @param task_id    Task of the caller, or NULL to read whatever the owner.
	 * @return The text; NULL with a pending error.
	 * @exception ResultStoreError, KeyError as ResultStore::get().
	 */

	char *get_text(const char *reference, const char *task_id);

	/**
	 * @brief Reads the sidecar record of a stored result.
	 *
	 * @param reference  Identifier returned by ResultStore::put().
	 * @return The record (schema_version, reference, sha256, byte_count, task_id,
	 *         metadata); NULL with a pending error.
	 * @exception ResultStoreError for a malformed reference or record.
	 * @exception KeyError when nothing is stored under the reference.
	 */

	sp_val *metadata(const char *reference);

	/**
	 * @brief Tells whether both files of a result are present.
	 *
	 * @param reference  Identifier to look for; a malformed one is simply absent.
	 * @return true when the bytes and the record both exist.
	 */

	bool exists(const char *reference);
};

#endif
