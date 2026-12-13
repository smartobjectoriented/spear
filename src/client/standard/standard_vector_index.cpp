/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Confined, rebuildable vector index for canonical standard source units.
 *
 * Each retrievable unit is embedded from its visible text and stored as one
 * unit-length float32 row of a matrix beside the index. The embedding
 * configuration, the model revision and where the model ran are all part of
 * the index fingerprint, so two materially different indexes never look alike.
 */

#include <fcntl.h>
#include <math.h>
#include <time.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>

#include <client/retrieval/embedding.h>
#include <client/standard/standard_progress.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_vector_index.h>
#include <client/standard/vector_matrix.h>

static const char *const LEGACY_CACHE_ENTRY = "[0-9a-f]{64}\\.json";

/** Texts per batch on this machine, as the local encoder batches by default. */

#define LOCAL_BATCH_SIZE 32

/**
 * @brief The current UTC time to the second, as "YYYY-MM-DDTHH:MM:SS+00:00".
 *
 * @return The timestamp.
 */

static char *utc_now(void)
{
	char text[64];
	time_t now = time(NULL);
	struct tm tm;

	gmtime_r(&now, &tm);
	strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S+00:00", &tm);

	return sp_strdup(text);
}

/**
 * @brief What the document prints around a unit, where the store recorded it.
 *
 * For a table row: the table's caption and its column headers. Structural
 * only, never a neighbouring provision, so nothing here can lend one
 * provision the modality of the one beside it. A unit whose store recorded
 * no grid contributes nothing.
 *
 * @param unit  The unit; NULL contributes nothing.
 * @return The non-empty caption and column headers, in that order.
 */

struct sp_strv *standard_vector_index_structural_context(
	const struct standard_document_unit *unit)
{
	struct sp_strv *parts = sp_strv_new();
	const struct standard_table_structure *structure;
	size_t i;

	if (!unit || !unit->table_structure)
		return parts;

	structure = unit->table_structure;

	if (!sp_empty(structure->caption))
		sp_strv_push(parts, structure->caption);

	for (i = 0; structure->columns && i < structure->columns->len; i++) {
		if (!sp_empty(structure->columns->items[i]))
			sp_strv_push(parts, structure->columns->items[i]);
	}

	return parts;
}

/**
 * @brief The text a unit is embedded from.
 *
 * Visible semantic metadata only: the section, the heading path, the
 * structural context and the text, one per line, empty parts left out.
 * Identity and storage metadata are excluded.
 *
 * @param unit  The unit.
 * @return The text.
 */

char *standard_vector_index_retrieval_text(const struct standard_document_unit *unit)
{
	struct sp_strv *parts = sp_strv_new();
	const char *candidates[4];
	size_t i;

	candidates[0] = !sp_empty(unit->section) ? sp_cat("Section ", unit->section, NULL) : "";
	candidates[1] = sp_join(" > ", unit->heading_path ? unit->heading_path : sp_strv_new());
	candidates[2] = sp_join(" ", standard_vector_index_structural_context(unit));
	candidates[3] = unit->text ? unit->text : "";

	for (i = 0; i < SP_ARRAY_LEN(candidates); i++) {
		if (!sp_empty(candidates[i]))
			sp_strv_push(parts, candidates[i]);
	}

	return sp_join("\n", parts);
}

/**
 * @brief The registry entry of a model, if the registry has it.
 *
 * @param model_id  Model name.
 * @return The entry, or NULL.
 */

static const struct embedding_model *registry_entry(const char *model_id)
{
	const struct embedding_model *models;
	size_t count, i;

	models = embedding_models(&count);

	for (i = 0; i < count; i++) {
		if (sp_streq(models[i].name, model_id))
			return &models[i];
	}

	return NULL;
}

/**
 * @brief A local embedder for an explicitly named model at a pinned revision.
 *
 * A standard's vector index is part of its identity, so the default model is
 * refused: it could change under the index. A model absent from this machine
 * is refused up front rather than discovered as a download during a rebuild.
 *
 * @param model_id        Model name, or a path to a model directory.
 * @param model_revision  Revision the model is pinned to.
 * @return The embedder; NULL with a pending error on failure.
 * @exception ValueError when the model is the default one or is not supported.
 * @exception RuntimeError when the model is not present locally.
 */

struct sentence_transformer_standard_embedder *sentence_transformer_standard_embedder_new(
	const char *model_id, const char *model_revision)
{
	struct sentence_transformer_standard_embedder *self;
	const struct embedding_model *entry;
	char *model_path;

	/*
	 * A standard's vector index is part of its identity, so the model must
	 * be named outright: the default could change under it.
	 */

	if (sp_streq(model_id, EMBEDDING_DEFAULT))
		return static_cast<struct sentence_transformer_standard_embedder*>(sp_raise(&ValueError,
				"standards require an explicit local SentenceTransformer model"));

	model_path = sp_path_expanduser(model_id);
	entry = registry_entry(model_id);

	if (!entry && !sp_fs_exists(model_path))
		return static_cast<struct sentence_transformer_standard_embedder*>(sp_raise(&ValueError, "unsupported standard embedding model ID"));

	/*
	 * Refused up front rather than discovered as a download attempt during
	 * a rebuild: indexing a licensed standard stays entirely local.
	 */

	if (!sp_fs_exists(model_path) && !embedding_is_cached(model_id, NULL))
		return static_cast<struct sentence_transformer_standard_embedder*>(sp_raise(&RuntimeError,
				"standard embedding model is not present in the local cache"));

	self = SP_NEW(struct sentence_transformer_standard_embedder);
	self->model_id = model_id;
	self->model_revision = model_revision;
	self->document_prefix = entry ? entry->document_prefix : "";
	self->query_prefix = entry ? entry->query_prefix : "";
	self->trust = entry ? entry->trust_remote_code : false;
	self->model = NULL;

	return self;
}

/**
 * @brief Prepares the backend on first use, offline.
 *
 * The hub variables are set before anything reads them: no request may ever
 * leave this machine. The handle is the encoding semantics the endpoint is
 * asked to apply.
 *
 * @param self  The embedder.
 * @return The semantics of a document encoding, a dict.
 */

static sp_val *load(struct sentence_transformer_standard_embedder *self)
{
	if (!self->model) {
		sp_env_setdefault("HF_HUB_OFFLINE", "1");
		sp_env_setdefault("HF_HUB_DISABLE_XET", "1");

		self->model = spv_dict_of(
			"model", spv_str(self->model_id),
			"prefix", spv_str(self->document_prefix),
			"max_seq_length", spv_int(EMBEDDING_MAX_SEQ),
			"normalize", spv_bool(true),
			"batch_size", spv_int(LOCAL_BATCH_SIZE),
			"trust_remote_code", spv_bool(self->trust),
			NULL);
	}

	return static_cast<sp_val*>(self->model);
}

/**
 * @brief Widens float vectors into the rows the index works with.
 *
 * @param vectors  The vectors.
 * @return The rows.
 */

static struct standard_vector_index_rows *rows_of(const struct vector_store_vectors *vectors)
{
	struct standard_vector_index_rows *rows = SP_NEW(struct standard_vector_index_rows);
	size_t i, total = vectors->count * vectors->dim;

	rows->count = vectors->count;
	rows->dimension = vectors->dim;
	rows->values = static_cast<double*>(sp_alloc_atomic(sizeof(double) * (total ? total : 1)));

	for (i = 0; i < total; i++)
		rows->values[i] = (double)vectors->data[i];

	return rows;
}

/**
 * @brief Embeds documents on this machine, unit-normalized.
 *
 * @param self   The embedder.
 * @param texts  Texts to embed; the model's document prefix is added to each.
 * @return The vectors; NULL with a pending error on failure.
 * @exception RuntimeError when the backend fails.
 */

struct standard_vector_index_rows *sentence_transformer_standard_embedder_embed_documents(
	struct sentence_transformer_standard_embedder *self, const struct sp_strv *texts)
{
	struct vector_store_vectors *vectors;

	vectors = embedding_endpoint_embed(texts, load(self), false);
	if (!vectors)
		return NULL;

	return rows_of(vectors);
}

/**
 * @brief Embeds one query on this machine, unit-normalized.
 *
 * @param self       The embedder.
 * @param text       The query; the model's query prefix is added to it.
 * @param dimension  Receives the number of components.
 * @return The vector; NULL with a pending error on failure.
 * @exception RuntimeError when the backend fails.
 */

double *sentence_transformer_standard_embedder_embed_query(
	struct sentence_transformer_standard_embedder *self, const char *text,
	size_t *dimension)
{
	struct standard_vector_index_rows *rows;
	struct vector_store_vectors *vectors;
	sp_val *semantics = spv_copy(load(self));

	spv_set_str(semantics, "prefix", self->query_prefix);

	vectors = embedding_endpoint_embed(sp_strv_of(text, NULL), semantics, false);
	if (!vectors)
		return NULL;

	if (vectors->count < 1)
		return static_cast<double*>(sp_raise(&IndexError, "index 0 is out of bounds for axis 0 with size 0"));

	rows = rows_of(vectors);
	*dimension = rows->dimension;

	return rows->values;
}

/**
 * @brief Adapter: embeds documents through a local embedder.
 *
 * @param self   struct sentence_transformer_standard_embedder *.
 * @param texts  Texts to embed.
 * @return The vectors; NULL with a pending error on failure.
 */

static struct standard_vector_index_rows *local_embed_documents(void *self,
								 const struct sp_strv *texts)
{
	return sentence_transformer_standard_embedder_embed_documents(static_cast<struct sentence_transformer_standard_embedder*>(self), texts);
}

/**
 * @brief Adapter: embeds a query through a local embedder.
 *
 * @param self       struct sentence_transformer_standard_embedder *.
 * @param text       The query.
 * @param dimension  Receives the number of components.
 * @return The vector; NULL with a pending error on failure.
 */

static double *local_embed_query(void *self, const char *text, size_t *dimension)
{
	return sentence_transformer_standard_embedder_embed_query(static_cast<struct sentence_transformer_standard_embedder*>(self), text, dimension);
}

/**
 * @brief The embedder as the index sees it.
 *
 * @param self  The embedder.
 * @return An embedder interface computing locally, with no target.
 */

struct local_standard_embedder *sentence_transformer_standard_embedder_as_embedder(
	struct sentence_transformer_standard_embedder *self)
{
	struct local_standard_embedder *embedder = SP_NEW(struct local_standard_embedder);

	embedder->model_id = self->model_id;
	embedder->model_revision = self->model_revision;
	embedder->embed_documents = local_embed_documents;
	embedder->embed_query = local_embed_query;
	embedder->self = self;

	return embedder;
}

/**
 * @brief An embedder that sends documents to a GPU host.
 *
 * The pinned revision is enforced on both ends: the host must resolve the
 * model to the same revision, or the index would be stamped with a revision
 * its vectors were not produced by.
 *
 * @param model_id        Model name.
 * @param model_revision  Revision the model is pinned to.
 * @param target          ssh target of the GPU host.
 * @return The embedder; NULL with a pending error on failure.
 * @exception ValueError when the model is the default one or is not supported.
 * @exception RuntimeError when the model is not present locally, the host
 *            cannot be reached, or it resolves the model to another revision.
 */

struct offloaded_standard_embedder *offloaded_standard_embedder_new(const char *model_id,
								    const char *model_revision,
								    const char *target)
{
	struct offloaded_standard_embedder *self = SP_NEW(struct offloaded_standard_embedder);
	char *remote;

	self->model_id = model_id;
	self->model_revision = model_revision;
	self->target = target;

	self->local = sentence_transformer_standard_embedder_new(model_id, model_revision);
	if (!self->local)
		return NULL;

	remote = standard_vector_index_remote_model_revision(model_id, target);
	SP_PROPAGATE(NULL);

	if (!sp_streq(remote, model_revision))
		return static_cast<struct offloaded_standard_embedder*>(sp_raise(&RuntimeError,
				"%s resolves %s to %s, not the pinned %s: the vectors would not "
				"match the fingerprint they are stamped with", target, model_id,
				!sp_empty(remote) ? remote : "nothing", model_revision));

	return self;
}

/**
 * @brief Which machine computed the vectors, without saying where it is.
 *
 * The label enters the index fingerprint, so it must tell two hosts apart;
 * it also travels wherever the index does, so it must not be the ssh target
 * itself, which is an account and an address.
 *
 * @param self  The embedder.
 * @return standard_vector_index_offload_label() of the target.
 */

char *offloaded_standard_embedder_compute_label(const struct offloaded_standard_embedder *self)
{
	return standard_vector_index_offload_label(self->target);
}

/**
 * @brief The label indexes were stamped with before: the target verbatim.
 *
 * Read once, to carry an existing cache over without embedding it again.
 *
 * @param self  The embedder.
 * @return "offload:" followed by the target.
 */

char *offloaded_standard_embedder_legacy_compute_label(
	const struct offloaded_standard_embedder *self)
{
	return sp_cat("offload:", self->target, NULL);
}

/**
 * @brief Embeds documents on the GPU host.
 *
 * There is no fallback to this machine: for a corpus of this size it would
 * saturate the CPU for what the host does in seconds.
 *
 * @param self   The embedder.
 * @param texts  Texts to embed.
 * @return The vectors; NULL with a pending error on failure.
 * @exception RuntimeError when embedding on the host fails.
 */

struct standard_vector_index_rows *offloaded_standard_embedder_embed_documents(
	struct offloaded_standard_embedder *self, const struct sp_strv *texts)
{
	struct vector_store_vectors *vectors;

	vectors = embedding_embed_remote(texts, self->model_id, self->target, 16, true);
	if (!vectors) {
		if (sp_err())
			return NULL;

		return static_cast<struct standard_vector_index_rows*>(sp_raise(&RuntimeError,
				"embedding on %s failed; refusing to fall back to local CPU for "
				"a corpus this size — fix the host or unset "
				"SPEAR_STANDARD_EMBED_REMOTE", self->target));
	}

	return rows_of(vectors);
}

/**
 * @brief Embeds one query on this machine.
 *
 * @param self       The embedder.
 * @param text       The query.
 * @param dimension  Receives the number of components.
 * @return The vector; NULL with a pending error on failure.
 * @exception RuntimeError when the backend fails.
 */

double *offloaded_standard_embedder_embed_query(struct offloaded_standard_embedder *self,
						const char *text, size_t *dimension)
{
	return sentence_transformer_standard_embedder_embed_query(self->local, text, dimension);
}

/**
 * @brief Adapter: embeds documents on the GPU host.
 *
 * @param self   struct offloaded_standard_embedder *.
 * @param texts  Texts to embed.
 * @return The vectors; NULL with a pending error on failure.
 */

static struct standard_vector_index_rows *offload_embed_documents(void *self,
								   const struct sp_strv *texts)
{
	return offloaded_standard_embedder_embed_documents(static_cast<struct offloaded_standard_embedder*>(self), texts);
}

/**
 * @brief Adapter: embeds a query on this machine for an offloading embedder.
 *
 * @param self       struct offloaded_standard_embedder *.
 * @param text       The query.
 * @param dimension  Receives the number of components.
 * @return The vector; NULL with a pending error on failure.
 */

static double *offload_embed_query(void *self, const char *text, size_t *dimension)
{
	return offloaded_standard_embedder_embed_query(static_cast<struct offloaded_standard_embedder*>(self), text, dimension);
}

/**
 * @brief The embedder as the index sees it.
 *
 * @param self  The embedder.
 * @return An embedder interface carrying the target and both compute labels.
 */

struct local_standard_embedder *offloaded_standard_embedder_as_embedder(
	struct offloaded_standard_embedder *self)
{
	struct local_standard_embedder *embedder = SP_NEW(struct local_standard_embedder);

	embedder->model_id = self->model_id;
	embedder->model_revision = self->model_revision;
	embedder->compute_label = offloaded_standard_embedder_compute_label(self);
	embedder->legacy_compute_label = offloaded_standard_embedder_legacy_compute_label(self);
	embedder->target = self->target;
	embedder->embed_documents = offload_embed_documents;
	embedder->embed_query = offload_embed_query;
	embedder->self = self;

	return embedder;
}

/**
 * @brief The compute label of an offload target.
 *
 * @param target  ssh target of the GPU host.
 * @return "offload:host-" and the first 12 hex digits of the target's SHA-256.
 */

char *standard_vector_index_offload_label(const char *target)
{
	return sp_cat("offload:host-", sp_slice(sp_sha256_hex(target), 0, 12), NULL);
}

/**
 * @brief What the default branch of a model resolves to in the GPU host's cache.
 *
 * NULL is a valid answer: test sp_err() after the call.
 *
 * @param model_id  Model name.
 * @param target    ssh target of the GPU host.
 * @return The revision, or NULL when the host's cache does not hold the model.
 * @exception RuntimeError when the host cannot be reached.
 */

char *standard_vector_index_remote_model_revision(const char *model_id, const char *target)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *done;
	struct sp_strv *command, *lines;
	char *slug, *out;

	slug = sp_cat("models--", sp_replace(model_id, "/", "--"), NULL);
	command = sp_strv_of("ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=15", NULL);
	sp_strv_extend(command, embedding_remote_ssh_opts());
	sp_strv_push(command, target);
	sp_strv_push(command, sp_fmt("cat ~/.cache/huggingface/hub/%s/refs/main", slug));

	opts.capture_output = true;
	opts.text = true;
	opts.timeout = 45;
	opts.raise_timeout = true;

	done = sp_proc_run(command, &opts);
	if (!done) {
		if (sp_err_is(&OSError) || sp_err_is(&SubprocessError)) {
			char *reason = sp_strdup(sp_err_msg());

			sp_err_clear();
			return static_cast<char*>(sp_raise(&RuntimeError, "cannot reach %s: %s", target, reason));
		}

		return NULL;
	}

	/*
	 * 255 is ssh's own failure: no connection, no authentication. Read as
	 * an empty cache it would claim the host resolves the model to nothing;
	 * the remote cat failing is the only real "nothing".
	 */

	if (done->returncode == 255) {
		lines = sp_splitlines(sp_strip(done->err ? done->err : ""), false);

		return static_cast<char*>(sp_raise(&RuntimeError, "cannot reach %s: %s", target,
				lines->len ? lines->items[lines->len - 1] : "ssh failed"));
	}

	out = sp_strip(done->out ? done->out : "");

	return sp_empty(out) ? NULL : out;
}

/**
 * @brief Every time this licensed corpus's text was sent to another machine.
 *
 * @param store        The standard store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The recorded disclosures, a list of dicts; empty when there is no
 *         record or it cannot be read. NULL with a pending error on failure.
 * @exception StandardStoreError when the revision's path is invalid.
 */

sp_val *standard_vector_index_offload_disclosures(struct standard_store *store,
						  const char *standard_id,
						  const char *revision)
{
	char *directory, *path, *text, *p;
	sp_val *raw = NULL, *entries;

	directory = standard_store_revision_dir(store, standard_id, revision, false);
	if (!directory)
		return NULL;

	path = sp_path_join(directory, STANDARD_VECTOR_INDEX_DISCLOSURE_FILE, NULL);

	if (!sp_fs_exists(path) || sp_fs_is_link(path))
		return spv_list();

	text = sp_fs_read_text(path);
	if (text)
		raw = sp_json_loads(text);

	if (sp_err()) {
		if (sp_err_is(&OSError) || sp_err_is(&ValueError)) {
			sp_err_clear();
			return spv_list();
		}

		return NULL;
	}

	switch (spv_kind(raw)) {
	case SPV_LIST:
		return spv_copy(raw);
	case SPV_DICT:
		return spv_from_strv(spv_keys(raw));
	case SPV_STR:
		entries = spv_list();
		p = (char *)spv_as_str(raw);

		while (*p) {
			const char *start = p;

			sp_utf8_next((const char **)&p);
			spv_append(entries, spv_str(sp_strndup(start, (size_t)(p - start))));
		}

		return entries;
	default:
		return static_cast<sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable",
				spv_is_bool(raw) ? "bool" : spv_is_int(raw) ? "int" :
				spv_is_float(raw) ? "float" : "NoneType"));
	}
}

/**
 * @brief Appends the fact that a licensed corpus left this machine.
 *
 * Part of no fingerprint, deliberately: the same model and revision produce
 * the same vectors wherever they run. It is a disclosure, and it has to
 * survive the next rebuild, which is why it appends.
 *
 * @param store        The standard store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param target       Host the text was sent to.
 * @param unit_count   Number of units sent.
 * @param model_id     Model they were embedded with.
 * @param at           When; NULL for the current UTC time, to the second.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the revision's path is invalid.
 * @exception OSError when the record cannot be written.
 */

int standard_vector_index_record_offload_disclosure(struct standard_store *store,
						    const char *standard_id,
						    const char *revision, const char *target,
						    int64_t unit_count, const char *model_id,
						    const char *at)
{
	sp_val *entries;
	char *directory, *text;

	entries = standard_vector_index_offload_disclosures(store, standard_id, revision);
	if (!entries)
		return -1;

	spv_append(entries, spv_dict_of("target", spv_str(target),
					"unit_count", spv_int(unit_count),
					"model_id", spv_str(model_id),
					"at", spv_str(!sp_empty(at) ? at : utc_now()),
					NULL));

	directory = standard_store_revision_dir(store, standard_id, revision, false);
	if (!directory)
		return -1;

	text = sp_json_dumps_ex(entries, SP_JSON_SORT_KEYS, 2);
	if (!text)
		return -1;

	return sp_fs_write_text(sp_path_join(directory, STANDARD_VECTOR_INDEX_DISCLOSURE_FILE,
					     NULL), text);
}

/**
 * @brief The embedder for a standard of this origin.
 *
 * Read from SPEAR_STANDARD_EMBED_MODEL, SPEAR_STANDARD_EMBED_REVISION and
 * SPEAR_STANDARD_EMBED_REMOTE. No model configured is not an error: vector
 * search is optional, and retrieval falls back to lexical. NULL is therefore
 * a valid answer: test sp_err() after the call.
 *
 * @param source_origin  Classification of the corpus; NULL for a licensed standard.
 * @param allow_offload  The operator allows this licensed corpus to be
 *                       embedded on the GPU host, for this one command.
 * @return The embedder, or NULL when none is configured.
 * @exception ValueError when no revision pins the model, or the model is unusable.
 * @exception RuntimeError when the model is absent or the GPU host disagrees.
 */

struct local_standard_embedder *standard_vector_index_configured_embedder(
	const char *source_origin, bool allow_offload)
{
	const char *model_id, *revision;
	char *target;

	if (!source_origin)
		source_origin = STANDARD_VECTOR_INDEX_LICENSED_ORIGIN;

	model_id = sp_env_get("SPEAR_STANDARD_EMBED_MODEL", NULL);

	if (sp_empty(model_id))
		return NULL;

	/*
	 * An unpinned revision is an error: the index fingerprint would
	 * otherwise depend on whatever the cache happened to hold.
	 */

	revision = sp_env_get("SPEAR_STANDARD_EMBED_REVISION", NULL);

	if (sp_empty(revision))
		return static_cast<struct local_standard_embedder*>(sp_raise(&ValueError,
				"SPEAR_STANDARD_EMBED_REVISION must pin the local model revision"));

	target = sp_strip(sp_env_get("SPEAR_STANDARD_EMBED_REMOTE", ""));

	if (!sp_empty(target) &&
	    (!sp_streq(source_origin, STANDARD_VECTOR_INDEX_LICENSED_ORIGIN) || allow_offload)) {
		struct offloaded_standard_embedder *offloaded =
			offloaded_standard_embedder_new(model_id, revision, target);

		return offloaded ? offloaded_standard_embedder_as_embedder(offloaded) : NULL;
	} else {
		struct sentence_transformer_standard_embedder *local =
			sentence_transformer_standard_embedder_new(model_id, revision);

		return local ? sentence_transformer_standard_embedder_as_embedder(local) : NULL;
	}
}

/**
 * @brief The configured embedder, strictly local whatever the origin.
 *
 * For callers that must not offload under any circumstance. NULL is a valid
 * answer: test sp_err() after the call.
 *
 * @return The embedder, or NULL when none is configured.
 * @exception ValueError when no revision pins the model, or the model is unusable.
 * @exception RuntimeError when the model is not present locally.
 */

struct local_standard_embedder *standard_vector_index_configured_local_embedder(void)
{
	return standard_vector_index_configured_embedder(STANDARD_VECTOR_INDEX_LICENSED_ORIGIN,
							 false);
}

/**
 * @brief Reads a stored vector as numbers, refusing an empty or non-finite one.
 *
 * @param vector     A list of numbers (a numeric string is read as its number).
 * @param dimension  Required length; 0 for any.
 * @param count      Receives the length.
 * @return The values; NULL with a pending error on failure.
 * @exception StandardStoreError when the vector is empty, of the wrong
 *            length, or holds a non-finite value.
 * @exception TypeError, ValueError when an item is not a number.
 */

static double *validated(const sp_val *vector, size_t dimension, size_t *count)
{
	size_t n, i = 0;
	double *values;
	sp_val *item;

	if (!spv_is_list(vector))
		return static_cast<double*>(sp_raise(&TypeError, "vector is not a list"));

	n = spv_len(vector);
	values = static_cast<double*>(sp_alloc_atomic(sizeof(double) * (n ? n : 1)));

	SPV_LIST_FOREACH(vector, item) {
		if (spv_is_number(item) || spv_is_bool(item)) {
			values[i++] = spv_as_float(item, 0.0);
		} else if (spv_is_str(item)) {
			if (!sp_parse_float(spv_as_str(item), &values[i]))
				return static_cast<double*>(sp_raise(&ValueError, "could not convert string to float: %s",
						sp_repr(spv_as_str(item))));
			i++;
		} else {
			return static_cast<double*>(sp_raise(&TypeError, "float() argument must be a string or a real "
					"number"));
		}
	}

	if (n == 0 || (dimension && n != dimension))
		return static_cast<double*>(sp_raise(&StandardStoreError, "vector dimension mismatch"));

	for (i = 0; i < n; i++) {
		if (!isfinite(values[i]))
			return static_cast<double*>(sp_raise(&StandardStoreError, "vector contains a non-finite value"));
	}

	*count = n;

	return values;
}

/**
 * @brief A stored vector scaled to unit length.
 *
 * @param vector     A list of numbers.
 * @param dimension  Required length; 0 for any.
 * @param count      Receives the length.
 * @return The values; NULL with a pending error on failure.
 * @exception StandardStoreError as validated(), or for a zero-length vector.
 */

static __attribute__((unused)) double *normalized(const sp_val *vector, size_t dimension,
						  size_t *count)
{
	double *values = validated(vector, dimension, count);
	double norm = 0.0;
	size_t i;

	if (!values)
		return NULL;

	for (i = 0; i < *count; i++)
		norm += values[i] * values[i];

	norm = sqrt(norm);

	if (norm <= 0)
		return static_cast<double*>(sp_raise(&StandardStoreError, "zero-length vector is invalid"));

	for (i = 0; i < *count; i++)
		values[i] /= norm;

	return values;
}

/**
 * @brief Accepts a stored vector verbatim; never derives again one already unit length.
 *
 * Dividing an already-normalized vector by its norm shifts its last digits,
 * which would change the index fingerprint, and so the binding, on a rebuild
 * that changed nothing.
 *
 * @param vector     A list of numbers.
 * @param dimension  Required length; 0 for any.
 * @param count      Receives the length.
 * @return The values; NULL with a pending error on failure.
 * @exception StandardStoreError as validated(), or when the vector is not unit length.
 */

static double *already_normalized(const sp_val *vector, size_t dimension, size_t *count)
{
	double *values = validated(vector, dimension, count);
	double norm = 0.0;
	size_t i;

	if (!values)
		return NULL;

	for (i = 0; i < *count; i++)
		norm += values[i] * values[i];

	if (fabs(sqrt(norm) - 1.0) > STANDARD_VECTOR_INDEX_UNIT_NORM_TOLERANCE)
		return static_cast<double*>(sp_raise(&StandardStoreError, "cached vector is not unit-normalized"));

	return values;
}

/** A configuration's embedding cache, as loaded. */

struct embedding_cache {
	struct sp_map *rows;		/**< text hash -> row index + 1, as a pointer-sized int */
	struct vector_matrix *matrix;	/**< NULL for an empty cache */
};

/**
 * @brief The two files of one configuration's cache.
 *
 * @param cache_dir           The cache directory.
 * @param config_fingerprint  The configuration's fingerprint.
 * @param matrix_path         Receives the matrix file.
 * @param meta_path           Receives the metadata file.
 */

static void cache_paths(const char *cache_dir, const char *config_fingerprint,
			char **matrix_path, char **meta_path)
{
	*matrix_path = sp_path_join(cache_dir, sp_fmt("cache-%s.npy", config_fingerprint), NULL);
	*meta_path = sp_path_join(cache_dir, sp_fmt("cache-%s.json", config_fingerprint), NULL);
}

/**
 * @brief The SHA-256 of a file, read in blocks.
 *
 * @param path  The file.
 * @return The hex digest; NULL with a pending error.
 */

static char *file_sha256(const char *path)
{
	struct sp_hash *digest = sp_hash_new(SP_HASH_SHA256);
	size_t size = (size_t)1 << 24;
	char *block = static_cast<char*>(sp_alloc_atomic(size));
	struct sp_err_state *pending;
	ssize_t got;
	int fd;

	fd = sp_fd_open(path, O_RDONLY, 0);
	if (fd < 0)
		return NULL;

	while ((got = sp_fd_read(fd, block, size)) > 0)
		sp_hash_update(digest, block, (size_t)got);

	pending = sp_err_fetch();
	sp_fd_close(fd);
	sp_err_restore(pending);

	if (got < 0)
		return NULL;

	return sp_hash_hexdigest(digest);
}

/**
 * @brief Loads one configuration's cache: rows by text hash, and the matrix.
 *
 * Anything that does not check out (a missing file, a checksum that does
 * not match, a shape that disagrees) is an empty cache: the vectors are
 * embedded again rather than trusted.
 *
 * @param cache_dir           The cache directory.
 * @param config_fingerprint  The configuration's fingerprint.
 * @return The cache, empty when unusable; never NULL, and no error is left pending.
 */

static struct embedding_cache *load_cache(const char *cache_dir, const char *config_fingerprint)
{
	struct embedding_cache *cache = SP_NEW(struct embedding_cache);
	struct vector_matrix *matrix;
	char *matrix_path, *meta_path, *digest;
	sp_val *meta, *hashes, *item;
	size_t row = 0;

	cache->rows = sp_map_new();
	cache_paths(cache_dir, config_fingerprint, &matrix_path, &meta_path);

	if (!sp_fs_is_file(matrix_path) || !sp_fs_is_file(meta_path) ||
	    sp_fs_is_link(matrix_path) || sp_fs_is_link(meta_path))
		return cache;

	meta = standard_store_read_json(meta_path);
	if (!meta)
		goto empty;

	hashes = spv_get(meta, "text_sha256");

	if (!spv_has(meta, "text_sha256") || !spv_is_list(hashes))
		goto empty;

	digest = file_sha256(matrix_path);
	if (!digest)
		goto empty;

	if (!spv_eq(spv_get(meta, "schema_version"),
		    spv_int(STANDARD_VECTOR_INDEX_CACHE_SCHEMA_VERSION)) ||
	    !spv_is_str(spv_get(meta, "config_fingerprint")) ||
	    !sp_streq(spv_as_str(spv_get(meta, "config_fingerprint")), config_fingerprint) ||
	    !spv_is_str(spv_get(meta, "sha256")) ||
	    !sp_streq(spv_as_str(spv_get(meta, "sha256")), digest))
		goto empty;

	matrix = vector_matrix_load(matrix_path);
	if (!matrix)
		goto empty;

	/* Rows are read as float32 in storage order; anything else is not usable. */

	if (matrix->ndim != 2 || matrix->rows != spv_len(hashes) ||
	    !sp_streq(matrix->descr, VECTOR_MATRIX_FLOAT32) || matrix->fortran_order)
		goto empty;

	SPV_LIST_FOREACH(hashes, item) {
		if (!spv_is_str(item))
			goto empty;

		sp_map_set(cache->rows, spv_as_str(item), (void *)(uintptr_t)(row + 1));
		row++;
	}

	cache->matrix = matrix;

	return cache;
empty:
	sp_err_clear();
	cache->rows = sp_map_new();
	cache->matrix = NULL;

	return cache;
}

/**
 * @brief Replaces a configuration's cache with the vectors of this rebuild.
 *
 * @param cache_dir           The cache directory.
 * @param config_fingerprint  The configuration's fingerprint.
 * @param config              The configuration.
 * @param text_hashes         Hash of each row's text, in row order.
 * @param matrix              The matrix file's bytes.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the cache directory is a symlink.
 */

static int save_cache(const char *cache_dir, const char *config_fingerprint,
		      const sp_val *config, const struct sp_strv *text_hashes,
		      struct sp_bytes matrix)
{
	char *matrix_path, *meta_path;
	struct sp_bytes meta;

	if (sp_fs_exists(cache_dir) && sp_fs_is_link(cache_dir))
		return SP_RAISE_INT(&StandardStoreError, "embedding cache path uses a symlink");

	cache_paths(cache_dir, config_fingerprint, &matrix_path, &meta_path);

	if (standard_store_atomic_write(matrix_path, matrix.data, matrix.len) < 0)
		return -1;

	meta = standard_schema_canonical_json(spv_dict_of(
		"schema_version", spv_int(STANDARD_VECTOR_INDEX_CACHE_SCHEMA_VERSION),
		"config_fingerprint", spv_str(config_fingerprint),
		"config", spv_copy(config),
		"sha256", spv_str(sp_sha256_hex_bytes(matrix.data, matrix.len)),
		"text_sha256", spv_from_strv(text_hashes),
		NULL));
	SP_PROPAGATE(-1);

	return standard_store_atomic_write(meta_path, meta.data, meta.len);
}

/**
 * @brief The one-file-per-vector entries a previous cache format left.
 *
 * @param cache_dir  The cache directory.
 * @return Their names; empty when the directory is absent. NULL with a
 *         pending error when it cannot be listed.
 */

static struct sp_set *legacy_cache_names(const char *cache_dir)
{
	struct sp_set *names = sp_set_new();
	struct sp_strv *found = sp_fs_listdir(cache_dir);
	size_t i;

	if (!found) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();
			return names;
		}

		return NULL;
	}

	for (i = 0; i < found->len; i++) {
		if (sp_re_fullmatch_p(LEGACY_CACHE_ENTRY, 0, found->items[i]))
			sp_set_add(names, found->items[i]);
	}

	return names;
}

/**
 * @brief Unit-length float32 rows, refused whole if any row is not a vector.
 *
 * @param vectors    The backend's vectors.
 * @param dimension  Components each must have.
 * @return count * dimension float32 values; NULL with a pending error.
 * @exception StandardStoreError when the dimension disagrees or is below 1,
 *            a value is not finite, or a vector has zero length.
 */

static float *normalized_rows(const struct standard_vector_index_rows *vectors,
			      size_t dimension)
{
	size_t i, j, total;
	float *rows;

	if (vectors->dimension != dimension || dimension < 1)
		return static_cast<float*>(sp_raise(&StandardStoreError, "vector dimension mismatch"));

	total = vectors->count * dimension;

	for (i = 0; i < total; i++) {
		if (!isfinite(vectors->values[i]))
			return static_cast<float*>(sp_raise(&StandardStoreError, "vector contains a non-finite value"));
	}

	rows = static_cast<float*>(sp_alloc_atomic(sizeof(float) * (total ? total : 1)));

	for (i = 0; i < vectors->count; i++) {
		const double *row = vectors->values + i * dimension;
		double norm = 0.0;

		for (j = 0; j < dimension; j++)
			norm += row[j] * row[j];

		norm = sqrt(norm);

		if (norm <= 0)
			return static_cast<float*>(sp_raise(&StandardStoreError, "zero-length vector is invalid"));

		for (j = 0; j < dimension; j++)
			rows[i * dimension + j] = (float)(row[j] / norm);
	}

	return rows;
}

/** The matrix a rebuild fills, allocated once its dimension is known. */

struct rebuild_matrix {
	float *values;
	size_t count;		/**< rows */
	size_t dimension;	/**< 0 until allocated */
};

/**
 * @brief The matrix, allocated on first use, refusing a second dimension.
 *
 * @param matrix     The rebuild's matrix.
 * @param dimension  Dimension of the rows about to be stored.
 * @return The values; NULL with a pending error.
 * @exception StandardStoreError when the dimension differs from the first one.
 */

static float *rows_for(struct rebuild_matrix *matrix, size_t dimension)
{
	if (!matrix->values) {
		size_t total = matrix->count * dimension;

		matrix->dimension = dimension;
		matrix->values = static_cast<float*>(sp_alloc_atomic(sizeof(float) * (total ? total : 1)));
	} else if (matrix->dimension != dimension) {
		return static_cast<float*>(sp_raise(&StandardStoreError, "vector dimension mismatch"));
	}

	return matrix->values;
}

/**
 * @brief Orders unit positions by their unit's source id.
 *
 * @param a    First position, as a pointer-sized int.
 * @param b    Second position.
 * @param ctx  The units vector.
 * @return Negative, zero or positive as strcmp.
 */

static int by_source_id(const void *a, const void *b, void *ctx)
{
	const struct sp_vec *units = static_cast<const struct sp_vec*>(ctx);
	const struct standard_document_unit *left = static_cast<const struct standard_document_unit*>(units->items[(uintptr_t)a]);
	const struct standard_document_unit *right = static_cast<const struct standard_document_unit*>(units->items[(uintptr_t)b]);

	return strcmp(left->source_id, right->source_id);
}

/**
 * @brief Removes files, ignoring any failure.
 *
 * @param paths  The files.
 */

static void unlink_quietly(const struct sp_strv *paths)
{
	size_t i;

	for (i = 0; i < paths->len; i++) {
		if (sp_fs_unlink(paths->items[i], false) < 0) {
			if (sp_err_is(&OSError))
				sp_err_clear();
		}
	}
}

/**
 * @brief Takes the vector of one position from a legacy one-file cache entry.
 *
 * Any failure to read the entry leaves the position to be embedded.
 *
 * @param cache_dir  The cache directory.
 * @param name       The entry's file name.
 * @param count      Receives the length.
 * @return The values, or NULL (no error pending) when the entry is unusable.
 */

static double *legacy_vector(const char *cache_dir, const char *name, size_t *count)
{
	sp_val *raw = standard_store_read_json(sp_path_join(cache_dir, name, NULL));
	double *values = NULL;

	if (raw && spv_has(raw, "vector"))
		values = already_normalized(spv_get(raw, "vector"), 0, count);

	if (!values)
		sp_err_clear();

	return values;
}

/**
 * @brief Builds and stores the vector index of a revision.
 *
 * Vectors of unchanged texts are taken from the embedding cache; only the
 * others are embedded, in chunks. A cached vector that is corrupt or not
 * unit length is embedded again, never trusted.
 *
 * @param store         The standard store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param embedder      Embedding backend.
 * @param created_at    Creation time; NULL for the current UTC time, to the second.
 * @param progress      Called as the rebuild advances; may be NULL.
 * @param progress_ctx  Passed to progress.
 * @return The manifest of the index stored; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus has no retrievable unit, the
 *            cache path is a symlink, or the backend returns too few vectors
 *            or vectors that are empty, of differing dimension, not finite,
 *            or of zero length.
 * @exception RuntimeError when the embedding backend fails.
 */

struct standard_vector_index_manifest *standard_vector_index_rebuild_vector_index(
	struct standard_store *store, const char *standard_id, const char *revision,
	const struct local_standard_embedder *embedder, const char *created_at,
	standard_progress_fn progress, void *progress_ctx)
{
	struct standard_ingestion_manifest *source;
	struct standard_vector_index_manifest *manifest;
	struct sp_vec *all_units, *units = sp_vec_new(), *order = sp_vec_new();
	struct sp_strv *texts = sp_strv_new(), *text_hashes = sp_strv_new(), *migrated;
	struct sp_strv *ids, *sorted_ids;
	struct embedding_cache *cache;
	struct sp_set *legacy;
	struct rebuild_matrix matrix = { 0 };
	struct sp_bytes encoded;
	const char *compute, *relabelled = NULL;
	char *config_fingerprint, *base, *cache_dir, *fingerprint, *label;
	sp_val *config, *text_hash_map, *sorted_hashes, *index;
	size_t i, j, start, dimension, *missing, missing_len = 0, count = 0;

	standard_progress_report(progress, progress_ctx, "verifying corpus", NULL, NULL);

	source = standard_store_verify_corpus(store, standard_id, revision, false);
	if (!source)
		return NULL;

	all_units = standard_store_load_units(store, standard_id, revision);
	if (!all_units)
		return NULL;

	for (i = 0; i < all_units->len; i++) {
		struct standard_document_unit *unit = static_cast<struct standard_document_unit*>(all_units->items[i]);

		if (unit->retrievable)
			sp_vec_push(units, unit);
	}

	if (units->len == 0)
		return static_cast<struct standard_vector_index_manifest*>(sp_raise(&StandardStoreError, "canonical corpus has no retrievable units"));

	/*
	 * Where the model ran belongs in the config, because it changes the
	 * answer: vectors from the GPU host differ from vectors computed here
	 * by more than float32 rounding. Left out, the fingerprint would claim
	 * two materially different indexes are the same one.
	 */

	compute = embedder->compute_label ? embedder->compute_label : "local";
	config = spv_dict_of("version", spv_str(STANDARD_VECTOR_INDEX_EMBEDDING_CONFIG_VERSION),
			     "model_id", spv_str(embedder->model_id),
			     "model_revision", spv_str(embedder->model_revision),
			     "compute", spv_str(compute),
			     "normalization", spv_str("l2-unit"),
			     NULL);

	config_fingerprint = standard_schema_sha256_json(config);
	if (!config_fingerprint)
		return NULL;

	base = standard_store_revision_dir(store, standard_id, revision, false);
	if (!base)
		return NULL;

	cache_dir = sp_path_join(base, "indexes", "embedding-cache", NULL);

	if (sp_fs_exists(cache_dir) && sp_fs_is_link(cache_dir))
		return static_cast<struct standard_vector_index_manifest*>(sp_raise(&StandardStoreError, "embedding cache path uses a symlink"));

	/*
	 * Rows follow the index's order, source ids sorted, so the matrix built
	 * here is the index's matrix and the cache's, byte for byte.
	 */

	for (i = 0; i < units->len; i++)
		sp_vec_push(order, (void *)(uintptr_t)i);

	sp_vec_sort(order, by_source_id, units);

	{
		struct sp_vec *ordered = sp_vec_new();

		for (i = 0; i < order->len; i++)
			sp_vec_push(ordered, units->items[(uintptr_t)order->items[i]]);

		units = ordered;
	}

	for (i = 0; i < units->len; i++) {
		char *text = standard_vector_index_retrieval_text(static_cast<const struct standard_document_unit*>(units->items[i]));

		sp_strv_push(texts, text);
		sp_strv_push(text_hashes, sp_sha256_hex(text));
	}

	cache = load_cache(cache_dir, config_fingerprint);

	/*
	 * A cache stamped with the previous, verbatim label holds the vectors
	 * this configuration would compute: same model, revision and host. It is
	 * reused, then removed below, since it names the host.
	 */

	if (!cache->matrix && embedder->legacy_compute_label &&
	    !sp_streq(embedder->legacy_compute_label, compute)) {
		sp_val *legacy_config = spv_copy(config);
		char *legacy_fingerprint;

		spv_set_str(legacy_config, "compute", embedder->legacy_compute_label);

		legacy_fingerprint = standard_schema_sha256_json(legacy_config);
		if (!legacy_fingerprint)
			return NULL;

		cache = load_cache(cache_dir, legacy_fingerprint);

		if (cache->matrix)
			relabelled = legacy_fingerprint;
	}

	legacy = legacy_cache_names(cache_dir);
	if (!legacy)
		return NULL;

	matrix.count = units->len;
	missing = static_cast<size_t*>(sp_alloc_atomic(sizeof(size_t) * units->len));
	migrated = sp_strv_new();

	for (i = 0; i < text_hashes->len; i++) {
		const char *text_hash = text_hashes->items[i];
		uintptr_t row;
		char *key, *name;
		double *vector;

		standard_progress_report(progress, progress_ctx, "embedding cache",
					 spv_int((int64_t)i + 1), spv_int((int64_t)texts->len));

		row = cache->matrix ? (uintptr_t)sp_map_get(cache->rows, text_hash) : 0;

		if (row) {
			const float *cached = vector_matrix_row(cache->matrix, row - 1);
			size_t dim = cache->matrix->dimension;
			double norm = 0.0;
			bool finite = true;

			for (j = 0; j < dim; j++) {
				double value = (double)cached[j];

				finite = finite && isfinite(value);
				norm += value * value;
			}

			/* A corrupt or non-unit cache entry is embedded again, never trusted. */

			if (finite && fabs(sqrt(norm) - 1.0) <=
			    STANDARD_VECTOR_INDEX_UNIT_NORM_TOLERANCE) {
				float *rows = rows_for(&matrix, dim);

				if (!rows)
					return NULL;

				memcpy(rows + i * dim, cached, sizeof(float) * dim);
				continue;
			}
		}

		key = standard_schema_sha256_json(spv_dict_of(
			"config", spv_str(config_fingerprint),
			"retrieval_text_sha256", spv_str(text_hash),
			NULL));
		if (!key)
			return NULL;

		name = sp_cat(key, ".json", NULL);

		if (sp_set_has(legacy, name)) {
			vector = legacy_vector(cache_dir, name, &count);

			if (vector) {
				float *rows = rows_for(&matrix, count);

				if (!rows)
					return NULL;

				for (j = 0; j < count; j++)
					rows[i * count + j] = (float)vector[j];

				sp_strv_push(migrated, name);
				continue;
			}
		}

		missing[missing_len++] = i;
	}

	if (missing_len) {
		/*
		 * In chunks, so a large corpus shows its progress and does not
		 * travel as one payload; each chunk is normalized straight into
		 * the matrix.
		 */

		label = sp_fmt("embedding (%s)", compute);

		for (start = 0; start < missing_len; start += STANDARD_VECTOR_INDEX_EMBED_CHUNK) {
			size_t end = start + STANDARD_VECTOR_INDEX_EMBED_CHUNK;
			struct sp_strv *chunk = sp_strv_new();
			struct standard_vector_index_rows *generated;
			float *normalized_chunk, *rows;

			if (end > missing_len)
				end = missing_len;

			/* Unthrottled: one call per chunk is already few. */

			if (progress)
				progress(progress_ctx, label, spv_int((int64_t)start),
					 spv_int((int64_t)missing_len));

			for (j = start; j < end; j++)
				sp_strv_push(chunk, texts->items[missing[j]]);

			generated = embedder->embed_documents(embedder->self, chunk);
			if (!generated)
				return NULL;

			if (generated->count != end - start)
				return static_cast<struct standard_vector_index_manifest*>(sp_raise(&StandardStoreError,
						"embedding backend returned a short result"));

			dimension = generated->count ? generated->dimension : 0;

			normalized_chunk = normalized_rows(generated, dimension);
			if (!normalized_chunk)
				return NULL;

			rows = rows_for(&matrix, dimension);
			if (!rows)
				return NULL;

			for (j = start; j < end; j++)
				memcpy(rows + missing[j] * dimension,
				       normalized_chunk + (j - start) * dimension,
				       sizeof(float) * dimension);
		}

		if (progress)
			progress(progress_ctx, label, spv_int((int64_t)missing_len),
				 spv_int((int64_t)missing_len));
	}

	if (!matrix.values || matrix.dimension < 1)
		return static_cast<struct standard_vector_index_manifest*>(sp_raise(&StandardStoreError, "vector dimension mismatch"));

	dimension = matrix.dimension;
	ids = sp_strv_new();

	for (i = 0; i < units->len; i++)
		sp_strv_push(ids, SP_VEC_AT(struct standard_document_unit, units, i)->source_id);

	encoded = standard_vector_index_encode_vectors(matrix.values, units->len, dimension);

	if (save_cache(cache_dir, config_fingerprint, config, text_hashes, encoded) < 0)
		return NULL;

	if (relabelled) {
		char *matrix_path, *meta_path;

		cache_paths(cache_dir, relabelled, &matrix_path, &meta_path);
		unlink_quietly(sp_strv_of(matrix_path, meta_path, NULL));
	}

	/*
	 * The entries just carried into the single-file cache are dead weight
	 * as files: one each, hundreds of thousands for a large document.
	 */

	for (i = 0; i < migrated->len; i++)
		unlink_quietly(sp_strv_of(sp_path_join(cache_dir, migrated->items[i], NULL), NULL));

	text_hash_map = spv_dict();

	for (i = 0; i < ids->len; i++)
		spv_set_str(text_hash_map, ids->items[i], text_hashes->items[i]);

	sorted_ids = sp_strv_sorted(spv_keys(text_hash_map));
	sorted_hashes = spv_dict();

	for (i = 0; i < sorted_ids->len; i++)
		spv_set(sorted_hashes, sorted_ids->items[i],
			spv_get(text_hash_map, sorted_ids->items[i]));

	index = spv_dict_of(
		"schema_version", spv_int(2),
		"standard_id", spv_str(standard_id),
		"revision", spv_str(revision),
		"embedding_config", config,
		"dimension", spv_int((int64_t)dimension),
		"ids", spv_from_strv(ids),
		"retrieval_text_sha256", sorted_hashes,
		"vectors", spv_dict_of(
			"file", spv_str(STANDARD_STORE_VECTORS_FILE),
			"dtype", spv_str("float32"),
			"shape", spv_list_of(2, spv_int((int64_t)ids->len),
					     spv_int((int64_t)dimension)),
			"sha256", spv_str(sp_sha256_hex_bytes(encoded.data, encoded.len)),
			NULL),
		NULL);

	fingerprint = standard_schema_sha256_json(spv_dict_of(
		"vector_index_version", spv_int(STANDARD_VECTOR_INDEX_VECTOR_INDEX_VERSION),
		"source_corpus_sha256", spv_str(source->corpus_manifest_sha256),
		"index", index,
		NULL));
	if (!fingerprint)
		return NULL;

	manifest = standard_vector_index_manifest_new();
	manifest->standard_id = standard_id;
	manifest->revision = revision;
	manifest->source_pdf_sha256 = source->source_pdf_sha256;
	manifest->source_corpus_sha256 = source->corpus_manifest_sha256;
	manifest->embedding_model_id = embedder->model_id;
	manifest->embedding_model_revision = embedder->model_revision;
	manifest->embedding_dimension = (int64_t)dimension;
	manifest->normalization_policy = "l2-unit";
	manifest->vector_index_format = STANDARD_STORE_VECTOR_FORMAT;
	manifest->vector_index_version = STANDARD_VECTOR_INDEX_VECTOR_INDEX_VERSION;
	manifest->indexed_source_count = (int64_t)sp_strv_unique(ids)->len;
	manifest->embedding_config_fingerprint = config_fingerprint;
	manifest->vector_index_fingerprint = fingerprint;
	manifest->created_at = !sp_empty(created_at) ? created_at : utc_now();

	if (standard_vector_index_manifest_post_init(manifest) < 0)
		return NULL;

	if (standard_store_save_vector_index(store, manifest, index, encoded.data, encoded.len) < 0)
		return NULL;

	return manifest;
}

/**
 * @brief The matrix file holding rows as float32, deterministically.
 *
 * @param rows       count * dimension values in row order.
 * @param count      Number of rows.
 * @param dimension  Values per row.
 * @return The file's bytes.
 */

struct sp_bytes standard_vector_index_encode_vectors(const float *rows, size_t count,
						     size_t dimension)
{
	return vector_matrix_encode(rows, count, dimension);
}

/**
 * @brief The vectors of a loaded index, by source id.
 *
 * For inspection and tests: a search reads index["matrix"] directly.
 *
 * @param index  An index as standard_store_load_vector_index() returns it.
 * @return A dict of source id to a list of floats, in index order.
 */

sp_val *standard_vector_index_vector_entries(const sp_val *index)
{
	const struct vector_matrix *matrix = static_cast<const struct vector_matrix*>(spv_as_ptr(spv_get(index, "matrix")));
	sp_val *ids = spv_get(index, "ids"), *entries = spv_dict();
	size_t i, j, n;

	n = spv_len(ids);

	if (!matrix)
		return entries;

	if (matrix->rows < n)
		n = matrix->rows;

	for (i = 0; i < n; i++) {
		const float *row = vector_matrix_row(matrix, i);
		sp_val *values = spv_list();

		for (j = 0; j < matrix->dimension; j++)
			spv_append(values, spv_float((double)row[j]));

		spv_set(entries, spv_str_or(spv_at(ids, (int64_t)i), ""), values);
	}

	return entries;
}

/**
 * @brief Cosine similarity of two unit-length vectors: their dot product.
 *
 * The result has no error value: test sp_err() after the call.
 *
 * @param left       First vector.
 * @param left_len   Its number of components.
 * @param right      Second vector.
 * @param right_len  Its number of components.
 * @return The dot product; 0 with a pending error on failure.
 * @exception StandardStoreError when the vectors differ in dimension.
 */

double standard_vector_index_cosine_similarity(const double *left, size_t left_len,
					       const double *right, size_t right_len)
{
	double total = 0.0;
	size_t i;

	if (left_len != right_len) {
		sp_raise(&StandardStoreError, "vector dimension mismatch");
		return 0.0;
	}

	for (i = 0; i < left_len; i++)
		total += left[i] * right[i];

	return total;
}
