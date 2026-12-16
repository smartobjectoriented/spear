/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Grounded, bounded change evidence for independent review.
 */

#include <client/evidence/diff_evidence.h>

#include <string.h>

#include <client/harness/checkpoint.h>
#include <common/sp_difflib.h>
#include <common/sp_hash.h>
#include <client/state/result_store.h>

/**
 * @brief Gives the SHA-256 of some bytes.
 *
 * @param value  The bytes; NULL for absent content.
 * @return The hexadecimal digest; NULL when value is NULL.
 */

static const char *digest(const struct sp_bytes *value)
{
	if (!value)
		return NULL;

	return sp_sha256_hex_bytes(value->data, value->len);
}

/**
 * @brief Copies a path collection, absent reading as empty.
 *
 * @param paths  The paths; NULL reads as none.
 * @return A fresh copy.
 */

static Strv *paths_or_empty(const Strv *paths)
{
	return paths ? paths->copy() : Strv::create();
}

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

DiffEvidence *DiffEvidence::create(const char *source, const Strv *changed_paths,
					   const char *preview, int64_t byte_count, bool truncated)
{
	DiffEvidence *self = SP_NEW(DiffEvidence);

	self->source = source;
	self->changed_paths = paths_or_empty(changed_paths);
	self->preview = preview;
	self->byte_count = byte_count;
	self->truncated = truncated;
	self->result_reference = NULL;
	self->binary_paths = Strv::create();
	self->external_change_paths = Strv::create();
	self->limitation = NULL;

	return self;
}

/**
 * @brief Gives a string as a value, NULL as None.
 *
 * @param s  The string or NULL.
 * @return The value.
 */

static sp_val *str_or_none(const char *s)
{
	return s ? spv_str(s) : NULL;
}

/**
 * @brief Gives the record as a dict, fields in declaration order.
 *
 * @param include_preview  false leaves the "preview" key out.
 * @return The dict; path collections are lists, absent strings are None.
 */

sp_val *DiffEvidence::to_val(bool include_preview) const
{
	sp_val *result = spv_dict();

	spv_set(result, "source", str_or_none(this->source));
	spv_set(result, "changed_paths", spv_from_strv(paths_or_empty(this->changed_paths)));

	if (include_preview)
		spv_set(result, "preview", str_or_none(this->preview));

	spv_set_int(result, "byte_count", this->byte_count);
	spv_set_bool(result, "truncated", this->truncated);
	spv_set(result, "result_reference", str_or_none(this->result_reference));
	spv_set(result, "binary_paths", spv_from_strv(paths_or_empty(this->binary_paths)));
	spv_set(result, "external_change_paths",
		spv_from_strv(paths_or_empty(this->external_change_paths)));
	spv_set(result, "limitation", str_or_none(this->limitation));

	return result;
}

/**
 * @brief Creates a diff evidence service.
 *
 * @param result_store         Store for diffs too long to show; NULL for none.
 * @param model_context_chars  Bound of a preview;
 *                             DIFF_EVIDENCE_MODEL_CONTEXT_CHARS by default.
 * @return The service; NULL with a pending error on failure.
 * @exception ValueError when the bound is below 256.
 */

DiffEvidenceService *DiffEvidenceService::create(ResultStore *result_store,
							  int64_t model_context_chars)
{
	DiffEvidenceService *self;

	if (model_context_chars < 256)
		return static_cast<DiffEvidenceService*>(sp_raise(&ValueError, "diff context limit is too small"));

	self = SP_NEW(DiffEvidenceService);
	self->result_store = result_store;
	self->model_context_chars = model_context_chars;

	return self;
}

/**
 * @brief Bounds a diff for the model, keeping the whole of it in the store.
 *
 * @param self            The service.
 * @param source          Where the diff comes from.
 * @param changed_paths   Paths the change touched.
 * @param content         The whole diff.
 * @param task_id         Task the diff belongs to.
 * @param binary_paths    Changes shown as hashes only.
 * @param external_paths  Files changed outside the task.
 * @return The evidence; NULL with a pending error when the store fails.
 */

static DiffEvidence *bounded(const DiffEvidenceService *self, const char *source,
				     const Strv *changed_paths, const char *content,
				     const char *task_id, const Strv *binary_paths,
				     const Strv *external_paths)
{
	size_t encoded = strlen(content);
	bool truncated = (int64_t)sp_cplen(content) > self->model_context_chars;
	const char *reference = NULL;
	DiffEvidence *evidence;
	char *preview;

	if (truncated && self->result_store) {
		struct sp_bytes bytes = { (const uint8_t *)content, encoded };
		sp_val *metadata = spv_dict_of("kind", spv_str("review_diff"),
					       "source", spv_str(source),
					       "changed_file_count",
					       spv_int(changed_paths ? (int64_t)changed_paths->len : 0),
					       NULL);
		ResultReference *stored = self->result_store->put(bytes,
								   task_id, metadata);

		if (!stored)
			return NULL;

		reference = stored->reference;
	}

	preview = sp_cpslice(content, 0, self->model_context_chars);

	if (truncated)
		preview = sp_cat(preview, sp_fmt("\n[diff bounded: %zu bytes; ", encoded),
				 !sp_empty(reference) ? sp_fmt("full evidence %s]", reference) :
							"no result store]",
				 NULL);

	evidence = DiffEvidence::create(source, changed_paths, preview, (int64_t)encoded, truncated);
	evidence->result_reference = reference;
	evidence->binary_paths = paths_or_empty(binary_paths);
	evidence->external_change_paths = paths_or_empty(external_paths);

	return evidence;
}

/**
 * @brief Reads bytes as strict UTF-8 text with no NUL.
 *
 * @param value  The bytes; NULL reads as empty.
 * @param out    Receives the text.
 * @return false when the bytes are not valid UTF-8 or carry a NUL.
 */

static bool decode_text(const struct sp_bytes *value, const char **out)
{
	if (!value || !value->len) {
		*out = "";

		return true;
	}

	if (!sp_utf8_valid((const char *)value->data, value->len) ||
	    memchr(value->data, '\0', value->len))
		return false;

	*out = sp_strndup((const char *)value->data, value->len);

	return true;
}

/**
 * @brief Gives the diff between a checkpoint's originals and the files as they are now.
 *
 * A file that no longer matches what the task left behind is listed in
 * `external_change_paths`. A binary file gets its hashes rather than a diff.
 *
 * @param manager     Manager that reads the checkpoint's original and current bytes.
 * @param checkpoint  The checkpoint whose mutated paths are compared.
 * @return The evidence, with source "checkpoint"; NULL with a pending error
 *         when the manager or the result store fails.
 */

DiffEvidence *DiffEvidenceService::from_checkpoint(CheckpointManager *manager,
						   const Checkpoint *checkpoint) const
{
	Checkpoint *target = (Checkpoint *)checkpoint;
	Strv *binary = Strv::create();
	Strv *external = Strv::create();
	Strv *changed = Strv::create();
	Buf *chunks = Buf::create();
	Strv *keys = (Map::keys(checkpoint->paths))->sorted();
	size_t i;

	for (i = 0; i < keys->len; i++) {
		const char *relative = keys->items[i];
		const CheckpointPath *item = static_cast<const CheckpointPath*>(checkpoint->paths->get(relative));
		const char *before, *after, *from_name, *to_name, *now;
		struct sp_bytes *original, *current;

		if (item->mutation_type == MUTATION_TYPE_NONE)
			continue;

		changed->push(relative);
		original = manager->original_bytes(target, relative);

		if (!original && sp_err())
			return NULL;

		current = manager->current_bytes(target, relative);

		if (!current && sp_err())
			return NULL;

		/*
		 * The file no longer matches what the task left behind, so
		 * something outside this task changed it. The reviewer is told,
		 * because the diff below is then not the whole story.
		 */

		now = digest(current);

		if (!(now ? item->post_mutation_hash && !strcmp(now, item->post_mutation_hash) :
			    !item->post_mutation_hash))
			external->push(relative);

		/*
		 * Binary files get their hashes rather than a diff. The NUL
		 * check is deliberate: bytes can decode cleanly and still not be
		 * text.
		 */

		if (!decode_text(original, &before) || !decode_text(current, &after)) {
			binary->push(relative);
			chunks->addf("Binary change %s: %s -> %s\n", relative,
				    sp_or(digest(original), "absent"), sp_or(now, "absent"));
			continue;
		}

		/* /dev/null is how a unified diff spells a creation or a deletion. */

		from_name = original ? sp_cat("a/", relative, NULL) : "/dev/null";
		to_name = current ? sp_cat("b/", relative, NULL) : "/dev/null";
		chunks->add(sp_unified_diff_text(before, after, from_name, to_name));
	}

	return bounded(this, "checkpoint", changed, chunks->str(), checkpoint->task_id,
		       binary, external);
}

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

DiffEvidence *DiffEvidenceService::from_git(const char *task_id,
						    diff_evidence_git_diff_fn provider, void *ctx,
						    const Strv *changed_paths) const
{
	struct sp_bytes output = provider(ctx);
	const char *payload;

	if (sp_err())
		return NULL;

	payload = sp_utf8_replace((const char *)output.data, output.len);

	return bounded(this, "git", changed_paths, payload, task_id, NULL, NULL);
}

/**
 * @brief Gives the evidence that no diff could be produced.
 *
 * @param changed_paths  Paths believed changed; NULL reads as none.
 * @param reason         Why; kept to its first 500 code points.
 * @return The evidence, with source "unavailable" and an empty preview.
 */

DiffEvidence *DiffEvidenceService::unavailable(const Strv *changed_paths,
						       const char *reason) const
{
	DiffEvidence *evidence = DiffEvidence::create("unavailable", changed_paths, "", 0,
							   false);

	evidence->limitation = sp_cpslice(reason, 0, 500);

	return evidence;
}
