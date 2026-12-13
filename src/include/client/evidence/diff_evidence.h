/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Grounded, bounded change evidence for independent review.
 */

#ifndef EVIDENCE_DIFF_EVIDENCE_H
#define EVIDENCE_DIFF_EVIDENCE_H

#include <common/sp.h>

class Checkpoint;
class CheckpointManager;
class DiffEvidence;
class DiffEvidenceService;
class ResultStore;

/**
 * @brief Produces the output of a read-only Git diff run by the caller.
 *
 * @param ctx  The caller's context.
 * @return The raw output; bytes that are not UTF-8 are replaced when read. On
 *         failure the provider leaves an error pending.
 */

typedef struct sp_bytes (*diff_evidence_git_diff_fn)(void *ctx);

/**
 * @brief Default bound, in code points, of the diff shown to the model.
 */

#define DIFF_EVIDENCE_MODEL_CONTEXT_CHARS 16000

/**
 * @brief One diff, bounded for the model, with where the whole of it is kept.
 */

class DiffEvidence {
public:
	const char *source;                     /**< "checkpoint", "git" or "unavailable". */
	Strv *changed_paths;
	const char *preview;                    /**< The diff, cut to the model's bound. */
	int64_t byte_count;                     /**< Size of the whole diff in UTF-8. */
	bool truncated;
	const char *result_reference;           /**< Stored whole diff; NULL when none. */
	Strv *binary_paths;           /**< Changes shown as hashes only. */
	Strv *external_change_paths;  /**< Files changed outside the task. */
	const char *limitation;                 /**< Why there is no diff; NULL when there is. */

	/**
	 * @brief Creates a diff evidence record.
	 *
	 * @param source         Where the diff comes from.
	 * @param changed_paths  Paths the change touched; NULL reads as none.
	 * @param preview        The bounded diff text.
	 * @param byte_count     Size of the whole diff in bytes.
	 * @param truncated      Whether `preview` is shorter than the whole diff.
	 * @return The record, with no reference, no limitation and empty
	 *         `binary_paths` and `external_change_paths`.
	 */

	static DiffEvidence *create(const char *source, const Strv *changed_paths,
					    const char *preview, int64_t byte_count,
					    bool truncated);

	/**
	 * @brief Gives the record as a dict, fields in declaration order.
	 *
	 * @param include_preview  false leaves the "preview" key out.
	 * @return The dict; path collections are lists, absent strings are None.
	 */

	sp_val *to_val(bool include_preview) const;
};

/**
 * @brief Builds diff evidence: checkpoint originals first, Git as an injected fallback.
 */

class DiffEvidenceService {
public:
	ResultStore *result_store; /**< Keeps the whole of a cut diff; may be NULL. */
	int64_t model_context_chars;       /**< Bound of a preview, in code points. */

	/**
	 * @brief Creates a diff evidence service.
	 *
	 * @param result_store         Store for diffs too long to show; NULL for none.
	 * @param model_context_chars  Bound of a preview;
	 *                             DIFF_EVIDENCE_MODEL_CONTEXT_CHARS by default.
	 * @return The service; NULL with a pending error on failure.
	 * @exception ValueError when the bound is below 256.
	 */

	static DiffEvidenceService *create(ResultStore *result_store,
						    int64_t model_context_chars);

	/**
	 * @brief Gives the evidence of a Git diff the caller ran at its own safe boundary.
	 *
	 * Git is never spawned here.
	 *
	 * @param task_id        Task the diff belongs to.
	 * @param provider       Produces the diff output.
	 * @param ctx            Context handed to `provider`.
	 * @param changed_paths  Paths the caller knows changed; NULL reads as none.
	 * @return The evidence, with source "git"; NULL with a pending error when the
	 *         provider or the result store fails.
	 */

	DiffEvidence *from_git(const char *task_id, diff_evidence_git_diff_fn provider,
				       void *ctx, const Strv *changed_paths) const;

	/**
	 * @brief Gives the evidence that no diff could be produced.
	 *
	 * @param changed_paths  Paths believed changed; NULL reads as none.
	 * @param reason         Why; kept to its first 500 code points.
	 * @return The evidence, with source "unavailable" and an empty preview.
	 */

	DiffEvidence *unavailable(const Strv *changed_paths,
					  const char *reason) const;
};

/**
 * @brief Gives the diff between a checkpoint's originals and the files as they are now.
 *
 * A file that no longer matches what the task left behind is listed in
 * `external_change_paths`. A binary file gets its hashes rather than a diff.
 *
 * @param self        The service.
 * @param manager     Manager that reads the checkpoint's original and current bytes.
 * @param checkpoint  The checkpoint whose mutated paths are compared.
 * @return The evidence, with source "checkpoint"; NULL with a pending error
 *         when the manager or the result store fails.
 */

DiffEvidence *
diff_evidence_service_from_checkpoint(const DiffEvidenceService *self,
				      CheckpointManager *manager,
				      const Checkpoint *checkpoint);

#endif
