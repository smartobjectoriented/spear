/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Whether a patch series reproduces an attached tree.
 *
 * An updiff that succeeds has only captured what it chose to capture. Whether
 * the series persists the tree is a separate fact, established here from
 * outside the turn: the recipe's pristine copy and its series, in a
 * disposable directory, with the patch tool as do_patch drives it, compared
 * against the attached tree. The working tree contributes nothing to the
 * reconstruction.
 *
 * Three things are never decided by the attached tree or the turn: the base
 * (the pristine copy is pinned by digest), the build-output rules (the
 * project's own exclude list and the ignore rules of the pristine copy) and
 * the verdict (nothing here reads what a command or the model reported).
 *
 * Only a file on one side alone can be build output; a file both trees hold
 * must be identical whatever its name. A link the attached tree alone holds
 * is the recipe's when the patched source beside the pristine copy holds the
 * same link. A file the reconstruction holds empty and the attached tree
 * does not hold is a deletion, the same state; not the reverse.
 *
 * Every failure to establish the result, of any kind, is a failure of the
 * check.
 */

#ifndef HARNESS_SAFEGUARDS_PERSISTENCE_CHECK_H
#define HARNESS_SAFEGUARDS_PERSISTENCE_CHECK_H

#include <common/sp.h>

/**
 * @brief Seconds one reconstruction may take, unless the caller says otherwise.
 */

#define PERSISTENCE_CHECK_TIMEOUT_SECONDS 300

/**
 * @brief The class holding the build's exclude list, relative to the project.
 */

#define PERSISTENCE_CHECK_CLASS "build/meta/classes/patch.bbclass"

/**
 * @brief The patch tool's command line, as do_patch drives it.
 *
 * @return A shared list, without the `-d <directory>` it is completed with;
 *         not to be modified.
 */

const struct sp_strv *persistence_check_patch(void);

/**
 * @brief The result of one check. Immutable once built.
 */

struct persistence_check_verification {
	bool verified;                 /**< PERSISTENCE_VERIFIED */
	const char *reason;            /**< why the check failed; "" when it did not */
	struct sp_strv *differences;   /**< one line per path that differs */
	int64_t patches;               /**< number of patches in the series */
	const char *base;              /**< digest of the pristine copy */
	const char *series;            /**< digest of the series */
	const char *reconstructed;     /**< digest of the compared state, rebuilt side */
	const char *attached;          /**< digest of the compared state, attached side */
	double seconds;                /**< how long the check took */
};

/**
 * @brief Builds a result with every other field at its default.
 *
 * @param verified  Whether the series reproduces the tree.
 * @param reason    Why it does not; NULL reads as "".
 * @return The result: no differences, no patches, empty digests, 0 seconds.
 */

struct persistence_check_verification *persistence_check_verification_new(bool verified,
									   const char *reason);

/**
 * @brief The result on one line, for the audit and the model.
 *
 * `PERSISTENCE_VERIFIED=true patches=3 differences=0 seconds=1.2 base=...`,
 * each digest cut to 16 characters, with ` reason=...` when there is one.
 *
 * @param self  Result to write.
 * @return The line.
 */

char *persistence_check_verification_summary(const struct persistence_check_verification *self);

/**
 * @brief Digest of a tree: every object's path, kind and content.
 *
 * The staging the attach leaves at the top (`.git`, `.pc`, `patches`) is left
 * out. A link is identified by its target, a file by its content.
 *
 * @param root  Top of the tree.
 * @return The hexadecimal SHA-256; NULL with a pending error on failure.
 * @exception OSError when an object of the tree cannot be read.
 */

char *persistence_check_tree_digest(const char *root);

/**
 * @brief Digest of a series: the name and content of every listed patch.
 *
 * @param patch_dir  Directory holding the patches.
 * @param listed     Patch file names, as the series lists them.
 * @return The hexadecimal SHA-256; NULL with a pending error on failure.
 * @exception OSError when a patch cannot be read.
 */

char *persistence_check_series_digest(const char *patch_dir, const struct sp_strv *listed);

/**
 * @brief do_diffcompose's exclude list, read from the project's own class.
 *
 * @param project  Top of the project.
 * @return The patterns, in the order the class lists them; NULL with a
 *         pending error on failure.
 * @exception OSError when the class cannot be read.
 * @exception ValueError when the class holds no `exclude_patterns = [...]`
 *            list, or the list is not a literal one.
 */

struct sp_strv *persistence_check_exclude_patterns(const char *project);

/**
 * @brief What differs between the attached tree and the rebuilt one.
 *
 * @param attached         The attached tree.
 * @param rebuilt          The tree reconstructed from the base and the series.
 * @param base             The pristine copy, whose ignore rules apply.
 * @param patterns         The build's exclude patterns, matched on each
 *                         component of a path one side alone holds.
 * @param deadline         Monotonic time by which the comparison must end.
 * @param attached_digest  Receives the digest of the attached state compared.
 * @param rebuilt_digest   Receives the digest of the rebuilt state compared.
 * @return One line per difference, empty when the trees agree; NULL with a
 *         pending error on failure, and then the digests are untouched.
 * @exception OSError when an object of either tree cannot be read.
 * @exception Exception when the deadline passed, the ignore rules could not
 *            be read, or git could not be run.
 */

struct sp_strv *persistence_check_differences(const char *attached, const char *rebuilt,
					      const char *base, const struct sp_strv *patterns,
					      double deadline, char **attached_digest,
					      char **rebuilt_digest);

/**
 * @brief Reconstructs a tree from its base and its series, and compares.
 *
 * Works on a copy of the base in a disposable directory, removed before
 * returning. Every failure, of any kind, is reported in the result's reason.
 *
 * @param tree       The attached tree.
 * @param base       The pristine copy.
 * @param pinned     Digest the session pinned for the pristine copy.
 * @param patterns   The build's exclude patterns.
 * @param patch_dir  Directory holding the patches.
 * @param listed     Patch file names, in the order they apply.
 * @param timeout    Seconds the whole check may take;
 *                   PERSISTENCE_CHECK_TIMEOUT_SECONDS by default.
 * @return The result. NULL only with a pending KeyboardInterrupt.
 */

struct persistence_check_verification *
persistence_check_verify(const char *tree, const char *base, const char *pinned,
			 const struct sp_strv *patterns, const char *patch_dir,
			 const struct sp_strv *listed, double timeout);

#endif
