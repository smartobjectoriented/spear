/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * The effect boundary for file mutations: verify what landed, before success.
 *
 * Success is reported only from what was observed afterwards, by reading the
 * filesystem back in the view the mutation ran in, never from a tool's own
 * claim. A failed or unverified mutation still reports whether the file was
 * seen to change, so that recovery sees what actually happened.
 */

#include <client/harness/safeguards/mutation_boundary.h>
#include <common/sp.h>
#include <common/sp_fs.h>

#define CHANGED_ANYWAY " -- and the file was observed to change anyway"

static const char *const effect_names[] = {
	"changed", /* MUTATION_EFFECT_CHANGED */
	"noop", /* MUTATION_EFFECT_NOOP */
	"failed", /* MUTATION_EFFECT_FAILED */
	"partial", /* MUTATION_EFFECT_PARTIAL */
	"unverified", /* MUTATION_EFFECT_UNVERIFIED */
};
static_assert(MUTATION_EFFECT_CHANGED == 0 && MUTATION_EFFECT_NOOP == 1 &&
	      MUTATION_EFFECT_FAILED == 2 && MUTATION_EFFECT_PARTIAL == 3 &&
	      MUTATION_EFFECT_UNVERIFIED == 4,
	      "the table follows the order of its enum");

/**
 * @brief How much is known of a file's state.
 */

enum signature_kind {
	SIGNATURE_ABSENT,  /**< the file is gone */
	SIGNATURE_UNKNOWN, /**< the file could not be looked at */
	SIGNATURE_STAT,    /**< the fields below hold its state */
};

/**
 * @brief What tells one state of a file from the next.
 */

struct signature {
	enum signature_kind kind;
	int64_t size;
	int64_t mtime_ns;
	int64_t ctime_ns;
	uint64_t ino;
};

/**
 * @brief The effect's wire value: "changed", "noop", "failed", "partial" or "unverified".
 *
 * @param effect  Effect to name.
 * @return A static string.
 */

const char *mutation_effect_str(enum mutation_effect effect)
{
	return effect_names[effect];
}

/**
 * @brief Reads an effect from its wire value.
 *
 * @param value   Text to read; NULL matches nothing.
 * @param effect  Receives the effect when the text names one.
 * @return false when the text names no effect, and then *effect is untouched.
 */

bool mutation_effect_parse(const char *value, enum mutation_effect *effect)
{
	size_t i;

	if (!value)
		return false;

	for (i = 0; i < SP_ARRAY_LEN(effect_names); i++) {
		if (sp_streq(value, effect_names[i])) {
			*effect = (enum mutation_effect)i;

			return true;
		}
	}

	return false;
}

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

struct mutation_outcome *mutation_outcome_new(enum mutation_effect effect, const char *path,
					      bool observed, const char *detail,
					      bool recovery_failed)
{
	struct mutation_outcome *self = SP_NEW(struct mutation_outcome);

	self->effect = effect;
	self->path = path;
	self->observed = observed;
	self->detail = detail ? detail : "";
	self->recovery_failed = recovery_failed;

	return self;
}

/**
 * @brief Whether the outcome may be reported as a completed mutation.
 *
 * Only a CHANGED or NOOP effect whose recovery was recorded. The observed
 * change of any other outcome stays visible to recovery, but it is never a
 * completion.
 *
 * @param self  Outcome to read.
 * @return true for a completion.
 */

bool mutation_outcome_verified(const struct mutation_outcome *self)
{
	return (self->effect == MUTATION_EFFECT_CHANGED || self->effect == MUTATION_EFFECT_NOOP) &&
	       !self->recovery_failed;
}

/**
 * @brief The file's exact bytes, or NULL when it cannot be read back.
 *
 * An existing file that cannot be read compares unequal to everything, so
 * it is never mistaken for a verified write.
 *
 * @param path  File to read.
 * @return The bytes; NULL, with no error, when they cannot be read.
 */

static struct sp_bytes *read_bytes(const char *path)
{
	struct sp_bytes *data = sp_fs_read_bytes(path);

	if (!data && sp_err_is(&OSError))
		sp_err_clear();

	return data;
}

/**
 * @brief Whether two readbacks hold the same content, both missing included.
 *
 * @param a  First readback; NULL when it failed.
 * @param b  Second readback; NULL when it failed.
 * @return true when both are missing or both hold the same bytes.
 */

static bool same_bytes(const struct sp_bytes *a, const struct sp_bytes *b)
{
	if (!a || !b)
		return !a && !b;

	return a->len == b->len && (a->len == 0 || memcmp(a->data, b->data, a->len) == 0);
}

/**
 * @brief What tells one state of a file from the next.
 *
 * A file that cannot be looked at compares unequal to everything, so it is
 * never mistaken for an unchanged one.
 *
 * @param path  File to look at.
 * @return The state; absent when the file is gone.
 */

static struct signature signature_of(const char *path)
{
	struct signature sig = { .kind = SIGNATURE_STAT };
	struct sp_stat state;

	if (sp_fs_stat(path, &state) < 0) {
		sig.kind = sp_err_is(&FileNotFoundError) ? SIGNATURE_ABSENT : SIGNATURE_UNKNOWN;
		sp_err_clear();

		return sig;
	}

	sig.size = state.size;
	sig.mtime_ns = state.mtime_ns;
	sig.ctime_ns = state.ctime_ns;
	sig.ino = state.ino;

	return sig;
}

/**
 * @brief Whether two states of a file are the same.
 *
 * @param a  First state.
 * @param b  Second state.
 * @return true when both are absent or both hold the same fields.
 */

static bool same_signature(const struct signature *a, const struct signature *b)
{
	if (a->kind == SIGNATURE_UNKNOWN || b->kind == SIGNATURE_UNKNOWN || a->kind != b->kind)
		return false;

	if (a->kind == SIGNATURE_ABSENT)
		return true;

	return a->size == b->size && a->mtime_ns == b->mtime_ns && a->ctime_ns == b->ctime_ns &&
	       a->ino == b->ino;
}

/**
 * @brief Takes a pending OSError or UnicodeError as the text of a failure.
 *
 * @return The error's message, its type name when the message is empty;
 *         NULL, leaving the error pending, when it is of another kind.
 */

static const char *consume_io_error(void)
{
	const char *error;

	if (!sp_err_is(&OSError) && !sp_err_is(&UnicodeError))
		return NULL;

	error = sp_err_msg();

	if (!*error)
		error = sp_err_type()->name;

	error = sp_strdup(error);
	sp_err_clear();

	return error;
}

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

struct mutation_outcome *mutation_boundary_observe_change(const char *path,
							  mutation_boundary_change_fn raw,
							  void *ctx)
{
	struct signature before = signature_of(path);
	struct signature after;
	const char *error = "";
	const char *verdict;
	bool observed;

	verdict = raw(ctx);

	if (!verdict && sp_err())
		return NULL;

	if (verdict && *verdict)
		error = verdict;

	after = signature_of(path);
	observed = !same_signature(&after, &before);

	if (*error)
		return mutation_outcome_new(observed ? MUTATION_EFFECT_PARTIAL : MUTATION_EFFECT_FAILED,
					    path, observed,
					    sp_cat(error, observed ? CHANGED_ANYWAY : "", NULL),
					    false);

	if (observed)
		return mutation_outcome_new(MUTATION_EFFECT_CHANGED, path, true, "", false);

	return mutation_outcome_new(MUTATION_EFFECT_NOOP, path, false,
				    "the file was observed unchanged", false);
}

/**
 * @brief The bytes a text is written as.
 *
 * Text is held as UTF-8 whose undecodable bytes were kept as they were, so
 * under the surrogate-escaping handler its bytes are the text itself. Any
 * other handler refuses those bytes.
 *
 * @param intended  Text to encode.
 * @param opts      Encoding and error handler; NULL = defaults.
 * @return The bytes; NULL with a pending error on failure.
 * @exception LookupError when the encoding is not UTF-8.
 * @exception UnicodeEncodeError when the text holds bytes the handler refuses.
 */

static struct sp_bytes *encode_text(const char *intended,
				    const struct mutation_boundary_write_opts *opts)
{
	const char *encoding = opts && opts->encoding ? opts->encoding : "utf-8";
	const char *errors = opts && opts->errors ? opts->errors : "surrogateescape";
	const char *spelling = sp_replace(sp_lower(encoding), "_", "-");
	struct sp_bytes *bytes = SP_NEW(struct sp_bytes);
	size_t len = strlen(intended);

	if (!sp_streq(spelling, "utf-8") && !sp_streq(spelling, "utf8") &&
	    !sp_streq(spelling, "u8") && !sp_streq(spelling, "utf"))
		return static_cast<struct sp_bytes*>(sp_raise(&LookupError, "unknown encoding: %s", encoding));

	if (!sp_streq(errors, "surrogateescape") && !sp_streq(errors, "surrogatepass") &&
	    !sp_utf8_valid(intended, len))
		return static_cast<struct sp_bytes*>(sp_raise(&UnicodeEncodeError,
				"'utf-8' codec can't encode characters: surrogates not allowed"));

	bytes->data = (const uint8_t *)intended;
	bytes->len = len;

	return bytes;
}

/**
 * @brief The common part of both writes: run, read back, judge.
 *
 * Intended text is encoded only once the write succeeded, so a text that
 * cannot be encoded raises after the I/O, never instead of it.
 *
 * @param path       File the write aims at.
 * @param bytes      Exact bytes the file must hold; NULL when given as text
 *                   or unknown.
 * @param text       Exact text the file must hold; NULL when given as bytes
 *                   or unknown.
 * @param opts       How the text is encoded; NULL = defaults.
 * @param raw_write  The real I/O.
 * @param ctx        Context handed to raw_write.
 * @return The outcome; NULL with a pending error when raw_write left one
 *         that is neither an OSError nor a UnicodeError, or when the text
 *         cannot be encoded.
 * @exception LookupError, UnicodeEncodeError as encode_text().
 */

static struct mutation_outcome *write_verified(const char *path, const struct sp_bytes *bytes,
					       const char *text,
					       const struct mutation_boundary_write_opts *opts,
					       mutation_boundary_io_fn raw_write, void *ctx)
{
	struct sp_bytes *before = read_bytes(path);
	const struct sp_bytes *expected;
	struct sp_bytes *after;
	const char *error = "";
	const char *detail;
	bool observed;
	bool was;

	if (raw_write(ctx) < 0) {
		error = consume_io_error();

		if (!error)
			return NULL;
	}

	after = read_bytes(path);
	observed = !same_bytes(after, before);

	if (*error)
		return mutation_outcome_new(observed ? MUTATION_EFFECT_PARTIAL : MUTATION_EFFECT_FAILED,
					    path, observed,
					    sp_cat(error, observed ? CHANGED_ANYWAY : "", NULL),
					    false);

	if (!bytes && !text)
		return mutation_outcome_new(observed ? MUTATION_EFFECT_CHANGED : MUTATION_EFFECT_NOOP,
					    path, observed,
					    observed ? "" : "the file content did not change", false);

	expected = bytes ? bytes : encode_text(text, opts);

	if (!expected)
		return NULL;

	if (same_bytes(after, expected)) {
		was = same_bytes(before, expected);

		return mutation_outcome_new(was ? MUTATION_EFFECT_NOOP : MUTATION_EFFECT_CHANGED,
					    path, observed,
					    was ? "the file already held exactly this content; "
						  "nothing was observed to change"
						: "",
					    false);
	}

	if (!after)
		detail = "the file could not be read back after the write";
	else
		detail = sp_fmt("the file holds %zu byte(s) where %zu were written", after->len,
				expected->len);

	return mutation_outcome_new(MUTATION_EFFECT_UNVERIFIED, path, observed, detail, false);
}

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

struct mutation_outcome *
mutation_boundary_write_and_verify(const char *path, const char *intended,
				   mutation_boundary_io_fn raw_write, void *ctx,
				   const struct mutation_boundary_write_opts *opts)
{
	return write_verified(path, NULL, intended, opts, raw_write, ctx);
}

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

struct mutation_outcome *
mutation_boundary_write_and_verify_bytes(const char *path, const struct sp_bytes *intended,
					 mutation_boundary_io_fn raw_write, void *ctx)
{
	return write_verified(path, intended, NULL, NULL, raw_write, ctx);
}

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

struct mutation_outcome *mutation_boundary_delete_and_verify(const char *path,
							     mutation_boundary_io_fn raw_delete,
							     void *ctx, bool tree)
{
	bool existed = sp_fs_lexists(path);
	const char *error = "";

	if (raw_delete(ctx) < 0) {
		error = consume_io_error();

		if (!error)
			return NULL;
	}

	if (!sp_fs_lexists(path))
		return mutation_outcome_new(existed ? MUTATION_EFFECT_CHANGED : MUTATION_EFFECT_NOOP,
					    path, existed,
					    existed ? "" : "the path was already absent; nothing "
							   "was observed to change",
					    false);

	if (*error)
		return mutation_outcome_new(tree ? MUTATION_EFFECT_PARTIAL : MUTATION_EFFECT_FAILED,
					    path, true,
					    sp_cat(error, tree ? " -- part of the tree may still be gone"
							       : "",
						   NULL),
					    false);

	return mutation_outcome_new(MUTATION_EFFECT_UNVERIFIED, path, true,
				    "the delete reported nothing, and the path is still there",
				    false);
}
