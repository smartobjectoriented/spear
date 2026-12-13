/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Crash-safe local filesystem storage for canonical training episodes.
 */

#ifndef TRAINING_TRAINING_STORE_H
#define TRAINING_TRAINING_STORE_H

#include <common/sp.h>

struct training_episode;

SP_EXC_DECLARE(TrainingStoreError);

/** Longest correction kept, in code points: a whole answer, not a document. */

#define TRAINING_STORE_MAX_CORRECTION_CHARS 64000

/**
 * @brief Store of sealed episodes, drafts and append-only manifests under one root.
 */

struct training_store {
	const char *root;        /**< Resolved absolute path. */
	const char *episodes;    /**< root/episodes */
	const char *drafts;      /**< root/drafts */
	const char *manifests;   /**< root/manifests */
};

/**
 * @brief Opens a store, creating its directories with owner-only access.
 *
 * @param root  Directory of the store; resolved to an absolute path.
 * @return The store; NULL with a pending error on failure.
 * @exception OSError when a directory cannot be created or restricted.
 */

struct training_store *training_store_new(const char *root);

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
				      const sp_val *payload);

/**
 * @brief Removes an episode's draft; a missing draft is not an error.
 *
 * @param self        Store.
 * @param episode_id  Identifier of the episode.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception TrainingStoreError when the identifier is unsafe.
 * @exception OSError when the file cannot be removed.
 */

int training_store_discard_draft(struct training_store *self, const char *episode_id);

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

sp_val *training_store_load_draft(struct training_store *self, const char *episode_id);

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
					const struct training_episode *episode);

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

bool training_store_exists(struct training_store *self, const char *episode_id);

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
						     const char *episode_id);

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
				  const char *verdict);

/**
 * @brief Gives the latest operator verdict on each episode that has one.
 *
 * @param self  Store.
 * @return Map from episode identifier to "good" or "bad" (values are
 *         const char *); NULL with a pending error on failure.
 * @exception OSError when the journal cannot be read.
 */

struct sp_map *training_store_operator_verdicts(struct training_store *self);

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
				     const char *text);

/**
 * @brief Gives the latest operator correction of each episode that has one.
 *
 * @param self  Store.
 * @return Map from episode identifier to corrected answer (values are
 *         const char *); NULL with a pending error on failure.
 * @exception OSError when the journal cannot be read.
 */

struct sp_map *training_store_operator_corrections(struct training_store *self);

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

const char *training_store_latest_episode_id(struct training_store *self, const char *session_id);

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
					       const char *eligibility);

#endif
