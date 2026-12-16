/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Confined, rebuildable vector index for canonical standard source units.
 *
 * Each retrievable unit is embedded from its visible text and stored as one
 * unit-length float32 row of a matrix beside the index. The embedding
 * configuration, the model revision and where the model ran are all part of
 * the index fingerprint, so two materially different indexes never look alike.
 */

#ifndef STANDARD_STANDARD_VECTOR_INDEX_H
#define STANDARD_STANDARD_VECTOR_INDEX_H

#include <common/sp.h>
#include <client/standard/standard_progress.h>

class OffloadedStandardEmbedder;
class SentenceTransformerStandardEmbedder;
class StandardDocumentUnit;
class StandardEmbedder;
class StandardStore;
class StandardVectorIndexManifest;

/** Version of the index layout: the vectors live in a float32 matrix file. */

#define STANDARD_VECTOR_INDEX_VECTOR_INDEX_VERSION 2

/** Version of the text a unit is embedded from. */

#define STANDARD_VECTOR_INDEX_EMBEDDING_CONFIG_VERSION "standard-retrieval-text-v1"

/** Classification of a corpus whose text must not leave this machine unasked. */

#define STANDARD_VECTOR_INDEX_LICENSED_ORIGIN "LICENSED_STANDARD"

/** The embedding model of a standard when nothing names one. */
#define STANDARD_VECTOR_INDEX_DEFAULT_MODEL "BAAI/bge-m3"

/** Per revision: every time a licensed corpus's text was sent to another machine. */

#define STANDARD_VECTOR_INDEX_DISCLOSURE_FILE "offload-disclosure.json"

/** How far from 1 the length of a stored vector may be and still be taken verbatim. */

#define STANDARD_VECTOR_INDEX_UNIT_NORM_TOLERANCE 1e-6

/**
 * Texts per embed_documents call during a rebuild: a multiple of every
 * backend's batch size, so each batch holds the texts it would have held in
 * one call and the vectors do not move.
 */

#define STANDARD_VECTOR_INDEX_EMBED_CHUNK 20000

/** Version of the embedding cache: one matrix per embedding configuration. */

#define STANDARD_VECTOR_INDEX_CACHE_SCHEMA_VERSION 2

/** Embeddings of several texts, as one dense matrix. */

struct standard_vector_index_rows {
	double *values;		/**< count * dimension components in row order */
	size_t count;		/**< number of vectors */
	size_t dimension;	/**< components per vector */
};

/**
 * @brief What the index needs from an embedding backend.
 */

class StandardEmbedder : public Object {
public:
	const char *model_id;
	const char *model_revision;
	const char *target;	/**< host documents are sent to; NULL for none */

	/**
	 * @brief Embeds documents, one vector per text and in the same order.
	 *
	 * @param texts  Texts to embed.
	 * @return The vectors; NULL with a pending error on failure.
	 */

	virtual struct standard_vector_index_rows *embed_documents(const Strv *texts) = 0;

	/**
	 * @brief Embeds one query.
	 *
	 * @param text       The query.
	 * @param dimension  Receives the number of components.
	 * @return The vector; NULL with a pending error on failure.
	 */

	virtual double *embed_query(const char *text, size_t *dimension) = 0;

	/**
	 * @brief Names the machine that computes the vectors.
	 *
	 * @return The label; NULL means "local".
	 */

	virtual char *compute_label() const;

	/**
	 * @brief Names the machine as older indexes recorded it.
	 *
	 * @return The label; NULL for none.
	 */

	virtual char *legacy_compute_label() const;
};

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

Strv *standard_vector_index_structural_context(
	const StandardDocumentUnit *unit);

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

char *standard_vector_index_retrieval_text(const StandardDocumentUnit *unit);

/** Strictly local embedder over one of the configured embedding models. */

class SentenceTransformerStandardEmbedder : public StandardEmbedder {
public:
	const char *document_prefix;	/**< prepended to every document */
	const char *query_prefix;	/**< prepended to every query */
	bool trust;			/**< the model needs its own loading code */
	void *model;			/**< backend handle, opened on first use */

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

	static SentenceTransformerStandardEmbedder *create(const char *model_id,
								     const char *model_revision);

	/**
	 * @brief Embeds documents on this machine, unit-normalized.
	 *
	 * @param texts  Texts to embed; the model's document prefix is added to each.
	 * @return The vectors; NULL with a pending error on failure.
	 * @exception RuntimeError when the backend fails.
	 */

	struct standard_vector_index_rows *embed_documents(const Strv *texts) override;

	/**
	 * @brief Embeds one query on this machine, unit-normalized.
	 *
	 * @param text       The query; the model's query prefix is added to it.
	 * @param dimension  Receives the number of components.
	 * @return The vector; NULL with a pending error on failure.
	 * @exception RuntimeError when the backend fails.
	 */

	double *embed_query(const char *text, size_t *dimension) override;
};

/**
 * @brief Documents embedded on the GPU host; queries never leave this machine.
 *
 * Indexing sends the standard's text to another machine while answering
 * sends only the user's question, which is why queries stay local whatever
 * the corpus's origin.
 */

class OffloadedStandardEmbedder : public StandardEmbedder {
public:
	SentenceTransformerStandardEmbedder *local;	/**< embeds the queries */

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

	static OffloadedStandardEmbedder *create(const char *model_id,
							  const char *model_revision,
							  const char *target);

	/**
	 * @brief Which machine computed the vectors, without saying where it is.
	 *
	 * The label enters the index fingerprint, so it must tell two hosts apart;
	 * it also travels wherever the index does, so it must not be the ssh target
	 * itself, which is an account and an address.
	 *
	 * @return standard_vector_index_offload_label() of the target.
	 */

	char *compute_label() const override;

	/**
	 * @brief The label indexes were stamped with before: the target verbatim.
	 *
	 * Read once, to carry an existing cache over without embedding it again.
	 *
	 * @return "offload:" followed by the target.
	 */

	char *legacy_compute_label() const override;

	/**
	 * @brief Embeds documents on the GPU host.
	 *
	 * There is no fallback to this machine: for a corpus of this size it would
	 * saturate the CPU for what the host does in seconds.
	 *
	 * @param texts  Texts to embed.
	 * @return The vectors; NULL with a pending error on failure.
	 * @exception RuntimeError when embedding on the host fails.
	 */

	struct standard_vector_index_rows *embed_documents(const Strv *texts) override;

	/**
	 * @brief Embeds one query on this machine.
	 *
	 * @param text       The query.
	 * @param dimension  Receives the number of components.
	 * @return The vector; NULL with a pending error on failure.
	 * @exception RuntimeError when the backend fails.
	 */

	double *embed_query(const char *text, size_t *dimension) override;
};

/**
 * @brief The compute label of an offload target.
 *
 * @param target  ssh target of the GPU host.
 * @return "offload:host-" and the first 12 hex digits of the target's SHA-256.
 */

char *standard_vector_index_offload_label(const char *target);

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

char *standard_vector_index_remote_model_revision(const char *model_id, const char *target);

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

sp_val *standard_vector_index_offload_disclosures(StandardStore *store,
						  const char *standard_id,
						  const char *revision);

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

int standard_vector_index_record_offload_disclosure(StandardStore *store,
						    const char *standard_id,
						    const char *revision, const char *target,
						    int64_t unit_count, const char *model_id,
						    const char *at);

/** The choices a command makes about the embedder; NULL or empty leaves one open. */
struct standard_vector_index_embedder_opts {
	const char *model_id;       /**< The model; the default is BAAI/bge-m3. */
	const char *model_revision; /**< Its revision; the default is the cached one. */
	const char *target;         /**< The GPU host; "" embeds here, NULL leaves it open. */
	bool allow_offload;         /**< A licensed corpus may go to the GPU host. */
};

/**
 * @brief The revision of a model the local model cache holds.
 *
 * @param model_id  Model name.
 * @return The commit refs/main names; NULL with a pending error when the
 *         model is not cached.
 * @exception ValueError when the cache has no revision for the model.
 */

char *standard_vector_index_cached_revision(const char *model_id);

/**
 * @brief The embedder for a standard of this origin.
 *
 * Each choice the options leave open falls back to the environment
 * (SPEAR_STANDARD_EMBED_MODEL, _REVISION and _REMOTE), then to a default:
 * BAAI/bge-m3, at the revision the local model cache holds, on this machine.
 *
 * @param source_origin  Classification of the corpus; NULL for a licensed standard.
 * @param opts           The command's choices; NULL for none.
 * @return The embedder; NULL with a pending error.
 * @exception ValueError when no revision pins the model, or the model is unusable.
 * @exception RuntimeError when the model is absent or the GPU host disagrees.
 */

StandardEmbedder *standard_vector_index_embedder(
	const char *source_origin, const struct standard_vector_index_embedder_opts *opts);

/**
 * @brief The embedder for a standard of this origin, as configured.
 *
 * standard_vector_index_embedder() with no choice but the offload consent.
 *
 * @param source_origin  Classification of the corpus; NULL for a licensed standard.
 * @param allow_offload  The operator allows this licensed corpus to be
 *                       embedded on the GPU host, for this one command.
 * @return The embedder; NULL with a pending error.
 * @exception ValueError when no revision pins the model, or the model is unusable.
 * @exception RuntimeError when the model is absent or the GPU host disagrees.
 */

StandardEmbedder *standard_vector_index_configured_embedder(
	const char *source_origin, bool allow_offload);

/**
 * @brief The configured embedder, strictly local whatever the origin.
 *
 * For callers that must not offload under any circumstance.
 *
 * @return The embedder; NULL with a pending error.
 * @exception ValueError when no revision pins the model, or the model is unusable.
 * @exception RuntimeError when the model is not present locally.
 */

StandardEmbedder *standard_vector_index_configured_local_embedder(void);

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

StandardVectorIndexManifest *standard_vector_index_rebuild_vector_index(
	StandardStore *store, const char *standard_id, const char *revision,
	StandardEmbedder *embedder, const char *created_at,
	standard_progress_fn progress, void *progress_ctx);

/**
 * @brief The matrix file holding rows as float32, deterministically.
 *
 * @param rows       count * dimension values in row order.
 * @param count      Number of rows.
 * @param dimension  Values per row.
 * @return The file's bytes.
 */

struct sp_bytes standard_vector_index_encode_vectors(const float *rows, size_t count,
						     size_t dimension);

/**
 * @brief The vectors of a loaded index, by source id.
 *
 * For inspection and tests: a search reads index["matrix"] directly.
 *
 * @param index  An index as StandardStore::load_vector_index() returns it.
 * @return A dict of source id to a list of floats, in index order.
 */

sp_val *standard_vector_index_vector_entries(const sp_val *index);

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
					       const double *right, size_t right_len);

#endif
