/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The effect boundary for file mutations: verify what landed, before success.
 *
 * A write that returned without an error has said only that the filesystem
 * accepted the call, not that the file holds the intended bytes, and not that
 * a deletion removed anything. Every file mutation passes through here, and
 * success is reported only from what was observed afterwards, in the same
 * filesystem view the mutation ran in.
 *
 * A PARTIAL or UNVERIFIED outcome is a failure as far as the model is told,
 * but the observed effect is still recorded so that recovery sees what
 * actually happened. The verdict comes from reading the filesystem back,
 * never from a tool's own claim.
 *
 * Depends on nothing of the CLI: the registry's handlers and the control
 * plane's host ports share one implementation of what "the file changed"
 * means.
 */

#ifndef HARNESS_SAFEGUARDS_MUTATION_BOUNDARY_H
#define HARNESS_SAFEGUARDS_MUTATION_BOUNDARY_H

#include <common/sp.h>

class MutationOutcome;

/**
 * @brief A mutation applied by some other program, with its own verdict.
 *
 * @param ctx  Caller's context.
 * @return The applier's failure text; NULL or "" when it reports none. NULL
 *         with a pending error when the mutation raised.
 */

typedef const char *(*mutation_boundary_change_fn)(void *ctx);

/**
 * @brief The real I/O of one write or one deletion.
 *
 * @param ctx  Caller's context.
 * @return 0, or -1 with a pending error.
 */

typedef int (*mutation_boundary_io_fn)(void *ctx);

/**
 * @brief What one file mutation was observed to do.
 */

enum mutation_effect {
	MUTATION_EFFECT_CHANGED,    /**< the intended state is on disk */
	MUTATION_EFFECT_NOOP,       /**< the file already held exactly this state */
	MUTATION_EFFECT_FAILED,     /**< the operation failed and nothing landed */
	MUTATION_EFFECT_PARTIAL,    /**< the operation failed and something landed anyway */
	MUTATION_EFFECT_UNVERIFIED, /**< no failure reported, and the readback does not match */
};

/**
 * @brief The effect's wire value: "changed", "noop", "failed", "partial" or "unverified".
 *
 * @param effect  Effect to name.
 * @return A static string.
 */

const char *mutation_effect_str(enum mutation_effect effect);

/**
 * @brief Reads an effect from its wire value.
 *
 * @param value   Text to read; NULL matches nothing.
 * @param effect  Receives the effect when the text names one.
 * @return false when the text names no effect, and then *effect is untouched.
 */

bool mutation_effect_parse(const char *value, enum mutation_effect *effect);

/**
 * @brief The observed result of one file mutation. Immutable once built.
 */

class MutationOutcome {
public:
	enum mutation_effect effect;
	const char *path;
	bool observed;        /**< the content differs from what the file held before the call */
	const char *detail;   /**< "" when there is nothing to add */
	bool recovery_failed; /**< the checkpoint could not record the observed effect */

	/**
	 * @brief Builds an outcome.
	 *
	 * @param effect           What was observed.
	 * @param path             File the mutation aimed at.
	 * @param observed         Whether the file's content was seen to change.
	 * @param detail           Explanation; NULL reads as "", the default.
	 * @param recovery_failed  Whether recording the effect for recovery failed;
	 *                         false by default.
	 * @return The outcome.
	 */

	static MutationOutcome *create(enum mutation_effect effect, const char *path,
					       bool observed, const char *detail,
					       bool recovery_failed);

	/**
	 * @brief Whether the outcome may be reported as a completed mutation.
	 *
	 * Only a CHANGED or NOOP effect whose recovery was recorded. The observed
	 * change of any other outcome stays visible to recovery, but it is never a
	 * completion.
	 *
	 * @return true for a completion.
	 */

	bool verified() const;
};

/**
 * @brief Optional settings of mutation_boundary_write_and_verify().
 */

struct mutation_boundary_write_opts {
	const char *encoding; /**< encoding the intended text is written in; NULL = "utf-8" */
	const char *errors;   /**< encoding error handler; NULL = "surrogateescape" */
};

/**
 * @brief Runs a mutation, then reports whether the file was observed to change.
 *
 * With no intended bytes to check against, the change itself is the only
 * claim success may rest on. A failure text with the file observed changed
 * is a PARTIAL: the applier said no, and the file moved anyway.
 *
 * @param path  File the mutation aims at.
 * @param raw   The mutation.
 * @param ctx   Context handed to raw.
 * @return The outcome; NULL with the pending error raw left, whatever it is.
 */

MutationOutcome *mutation_boundary_observe_change(const char *path,
							  mutation_boundary_change_fn raw,
							  void *ctx);

/**
 * @brief Runs a write of text, then verifies the file from the disk.
 *
 * Parent directories, encodings and newline handling stay the caller's;
 * nothing is added between the caller and the disk. An OSError or a
 * UnicodeError left by raw_write is consumed and becomes the detail of a
 * FAILED or PARTIAL outcome.
 *
 * @param path       File the write aims at.
 * @param intended   Exact text the file must hold afterwards; NULL when it
 *                   is unknown and only observation counts.
 * @param raw_write  The real I/O.
 * @param ctx        Context handed to raw_write.
 * @param opts       How the text is encoded; NULL = defaults.
 * @return The outcome; NULL with a pending error when raw_write left one of
 *         another kind, or when the text cannot be encoded.
 * @exception LookupError when opts names an unknown encoding.
 * @exception UnicodeEncodeError when the text does not fit the encoding.
 */

MutationOutcome *
mutation_boundary_write_and_verify(const char *path, const char *intended,
				   mutation_boundary_io_fn raw_write, void *ctx,
				   const struct mutation_boundary_write_opts *opts);

/**
 * @brief The same for intended content given as exact bytes.
 *
 * For content that is not text, or that holds a NUL byte.
 *
 * @param path       File the write aims at.
 * @param intended   Exact bytes the file must hold afterwards; NULL when
 *                   they are unknown and only observation counts.
 * @param raw_write  The real I/O.
 * @param ctx        Context handed to raw_write.
 * @return The outcome; NULL with a pending error when raw_write left one
 *         that is neither an OSError nor a UnicodeError.
 */

MutationOutcome *
mutation_boundary_write_and_verify_bytes(const char *path, const struct sp_bytes *intended,
					 mutation_boundary_io_fn raw_write, void *ctx);

/**
 * @brief Runs a deletion, then verifies the path's absence from the disk.
 *
 * An OSError or a UnicodeError left by raw_delete is consumed and becomes
 * the detail of a FAILED or PARTIAL outcome when the path is still there.
 *
 * @param path        Path the deletion aims at; a dangling link counts as present.
 * @param raw_delete  The real I/O.
 * @param ctx         Context handed to raw_delete.
 * @param tree        true for a recursive removal, whose failure can leave
 *                    part of the tree gone: a PARTIAL, never a plain FAILED.
 *                    false by default.
 * @return The outcome; NULL with a pending error when raw_delete left one of
 *         another kind.
 */

MutationOutcome *mutation_boundary_delete_and_verify(const char *path,
							     mutation_boundary_io_fn raw_delete,
							     void *ctx, bool tree);

#endif
