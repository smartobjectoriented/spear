/* SPDX-License-Identifier: Apache-2.0 */
/* Small filesystem-backed store for tool results kept out of model context. */

#ifndef STATE_RESULT_STORE_H
#define STATE_RESULT_STORE_H

#include <common/sp.h>

/**
 * @brief A result cannot be stored or read as asked (a ValueError).
 */

SP_EXC_DECLARE(ResultStoreError);

/**
 * @brief What a caller keeps of a stored result.
 */

struct result_reference {
	const char *reference; /**< "result_" and 64 hexadecimal digits. */
	int64_t byte_count;
	const char *sha256;    /**< Of the stored bytes. */
	const char *task_id;   /**< Task that produced the result, or NULL. */
};

/**
 * @brief Creates a reference.
 *
 * @param reference   Identifier of the stored result.
 * @param byte_count  Size of the stored bytes.
 * @param sha256      Hexadecimal digest of the stored bytes.
 * @param task_id     Owning task, or NULL.
 * @return The reference.
 */

struct result_reference *result_reference_new(const char *reference, int64_t byte_count,
					      const char *sha256, const char *task_id);

/**
 * @brief Stores bytes under opaque validated ids with sidecar metadata.
 */

struct result_store {
	const char *root; /**< Resolved directory of the store. */
};

/**
 * @brief Opens a store, creating its directory when missing.
 *
 * @param root  Directory of the store.
 * @return The store; NULL with a pending error.
 * @exception OSError when the directory cannot be created.
 */

struct result_store *result_store_new(const char *root);

/**
 * @brief Stores a byte string and its metadata.
 *
 * The reference is content-addressed, so storing the same output twice
 * costs nothing; the task id is mixed in so two tasks producing identical
 * output still get references of their own. Both files are written
 * atomically.
 *
 * @param self      The store.
 * @param content   The bytes to keep.
 * @param task_id   Owning task, or NULL.
 * @param metadata  A dict kept beside the result, or NULL for none; a value
 *                  that is not JSON keeps a bounded description.
 * @return The reference; NULL with a pending error.
 * @exception OSError when a file cannot be written.
 */

struct result_reference *result_store_put(struct result_store *self, struct sp_bytes content,
					  const char *task_id, const sp_val *metadata);

/**
 * @brief Stores a text as its UTF-8 bytes; see result_store_put().
 *
 * @param self      The store.
 * @param content   The text to keep.
 * @param task_id   Owning task, or NULL.
 * @param metadata  A dict kept beside the result, or NULL for none.
 * @return The reference; NULL with a pending error.
 * @exception OSError when a file cannot be written.
 */

struct result_reference *result_store_put_text(struct result_store *self, const char *content,
					       const char *task_id, const sp_val *metadata);

/**
 * @brief Reads a stored result back, checking its digest.
 *
 * A caller naming its task may only read results belonging to it or to no
 * task.
 *
 * @param self       The store.
 * @param reference  Identifier returned by result_store_put().
 * @param task_id    Task of the caller, or NULL to read whatever the owner.
 * @param out        Receives the stored bytes.
 * @return 0, or -1 with a pending error.
 * @exception ResultStoreError for a malformed reference or metadata, a
 *            result of another task, or a digest that no longer matches.
 * @exception KeyError when nothing is stored under the reference.
 */

int result_store_get(struct result_store *self, const char *reference, const char *task_id,
		     struct sp_bytes *out);

/**
 * @brief Reads a stored result as text; invalid UTF-8 becomes U+FFFD.
 *
 * @param self       The store.
 * @param reference  Identifier returned by result_store_put().
 * @param task_id    Task of the caller, or NULL to read whatever the owner.
 * @return The text; NULL with a pending error.
 * @exception ResultStoreError, KeyError as result_store_get().
 */

char *result_store_get_text(struct result_store *self, const char *reference,
			    const char *task_id);

/**
 * @brief Reads the sidecar record of a stored result.
 *
 * @param self       The store.
 * @param reference  Identifier returned by result_store_put().
 * @return The record (schema_version, reference, sha256, byte_count, task_id,
 *         metadata); NULL with a pending error.
 * @exception ResultStoreError for a malformed reference or record.
 * @exception KeyError when nothing is stored under the reference.
 */

sp_val *result_store_metadata(struct result_store *self, const char *reference);

/**
 * @brief Tells whether both files of a result are present.
 *
 * @param self       The store.
 * @param reference  Identifier to look for; a malformed one is simply absent.
 * @return true when the bytes and the record both exist.
 */

bool result_store_exists(struct result_store *self, const char *reference);

#endif
