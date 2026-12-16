/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The embedding function, defined once for indexing and for querying.
 *
 * Both must go through the same model: when they diverge the vector store
 * raises nothing and returns arbitrary neighbours. So the model name is
 * written into the collection metadata at indexing time and read back when
 * the collection is queried; a query never restates which model to use.
 *
 * The active embedder resolves in this order:
 *     SPEAR_EMBED_MODEL (environment) > active-embedder.conf > "store-default"
 *
 * "store-default" leaves the embedding to the vector store, which uses its
 * own default model: the functions here then return no vector at all.
 *
 * Vectors of the other models are computed by an OpenAI-compatible
 * /v1/embeddings endpoint (llama-server --embedding) named by SPEAR_EMBED_URL,
 * or, for indexing only, by a worker on another host reached over ssh with
 * the wire format of src/include/common/sp_embed_protocol.h. A configured remote host is
 * the embedder, never a preference to fall back from.
 */

#ifndef RETRIEVAL_EMBEDDING_H
#define RETRIEVAL_EMBEDDING_H

#include <common/sp.h>
#include <common/sp_embed_protocol.h>

#include <client/retrieval/vector_store.h>

class EmbeddingModel;

/**
 * @brief A configured remote embedder produced no vectors.
 *
 * Raised, never swallowed: computing the vectors somewhere else would fill
 * one collection from two machines. Derives from RuntimeError.
 */

SP_EXC_DECLARE(RemoteEmbeddingError);

/**
 * @brief The embedding endpoint is not configured, failed, or does not serve the model.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(EmbeddingEndpointError);

/** @brief The embedder that leaves the embedding to the vector store. */

#define EMBEDDING_DEFAULT "store-default"

/**
 * @brief Former name of EMBEDDING_DEFAULT, still accepted.
 *
 * Configuration files and indexes written before the rename carry it.
 */

#define EMBEDDING_DEFAULT_ALIAS "chroma-default"

/** @brief Tokens of a text a model reads at most; the rest is cut. */

#define EMBEDDING_MAX_SEQ 1024

/** @brief Texts sent to the model per batch when the caller names no size. */

#define EMBEDDING_BATCH_SIZE 16

/** @brief Suffix of the collection an index is built in before it replaces the live one. */

#define EMBEDDING_STAGING_SUFFIX "__building"

/** @brief Collection metadata key holding the model a collection was indexed with. */

#define EMBEDDING_MODEL_KEY "embed_model"

/** @brief Environment variable naming the embedding endpoint. */

#define EMBEDDING_URL_ENV "SPEAR_EMBED_URL"

/**
 * @brief One embedder of the registry.
 *
 * The prefixes are asymmetric for some models: applied on the wrong side, or
 * not at all, they cost recall.
 */

class EmbeddingModel {
public:
	const char *name;            /**< Model identifier, also the name asked of the endpoint. */
	const char *document_prefix; /**< Prepended to every corpus text. */
	const char *query_prefix;    /**< Prepended to a query. */
	bool trust_remote_code;      /**< Whether the model ships code of its own to run. */

	/**
	 * @brief Looks a model up in the registry.
	 *
	 * @param name  Model identifier.
	 * @return Its entry; NULL when the registry does not have it.
	 */

	static const EmbeddingModel *find(const char *name);
};

/**
 * @brief Gives the registry of embedders.
 *
 * @param count  Receives the number of entries.
 * @return The entries in registry order, EMBEDDING_DEFAULT first.
 */

const EmbeddingModel *embedding_models(size_t *count);

/**
 * @brief Gives the file naming the active embedder.
 *
 * @return active-embedder.conf in the application directory.
 */

const char *embedding_active_conf(void);

/**
 * @brief Gives the file naming the card the embedding work is pinned on.
 *
 * @return active-gpu.conf in the application directory.
 */

const char *embedding_gpu_conf(void);

/**
 * @brief Gives the file naming the remote embedding host and its ssh options.
 *
 * @return active-embed-remote.conf in the application directory.
 */

const char *embedding_remote_conf(void);

/**
 * @brief Gives the file holding the worker command to run on the remote host.
 *
 * @return active-embed-remote-cmd.conf in the application directory.
 */

const char *embedding_remote_cmd_conf(void);

/**
 * @brief Gives the file naming the embedding endpoint.
 *
 * @return active-embed-url.conf in the application directory.
 */

const char *embedding_url_conf(void);

/**
 * @brief Pins the GPU work of this process and of its children on one card.
 *
 * Leaves an explicit CUDA_VISIBLE_DEVICES alone. Otherwise exports the UUID
 * of SPEAR_GPU_UUID, else the one written in embedding_gpu_conf(): a UUID
 * rather than an index, which changes with the enumeration order. Applied
 * before the first vector of the process is computed; calling it again is
 * harmless.
 */

void embedding_pin_gpu(void);

/**
 * @brief Gives the embedder in use.
 *
 * @return SPEAR_EMBED_MODEL, else the content of embedding_active_conf(),
 *         when that names a model of the registry; else EMBEDDING_DEFAULT.
 */

const char *embedding_active_model(void);

/**
 * @brief Tells whether a model is in the local model cache.
 *
 * @param model  Model identifier.
 * @param env    Environment to resolve the cache from (const char * values);
 *               NULL for the process's.
 * @return true when the cache holds a directory for the model.
 */

bool embedding_is_cached(const char *model, const Map *env);

/**
 * @brief Gives the local model cache, resolved in the documented order.
 *
 * @param env  Environment (const char * values); NULL for the process's.
 * @return HF_HUB_CACHE; else "hub" under HF_HOME; else "huggingface/hub"
 *         under XDG_CACHE_HOME, or under ~/.cache.
 */

const char *embedding_hub_cache_dir(const Map *env);

/**
 * @brief Decides whether the model hub is kept out of a load.
 *
 * Going offline is conditional: it turns a first download into a failure.
 *
 * @param model  Model identifier.
 * @param env    Environment (const char * values); NULL for the process's.
 * @return false when HF_HUB_OFFLINE is set, whatever its value: an explicit
 *         choice is left alone. Otherwise whether the model is cached.
 */

bool embedding_should_go_offline(const char *model, const Map *env);

/**
 * @brief Tells whether a model already answered in this process, without asking it.
 *
 * The first vector of a session waits for the endpoint to load the model;
 * the caller wants to say so before the terminal goes quiet.
 *
 * @param model         Model identifier; NULL for the active one.
 * @param for_indexing  Whether the use is indexing rather than querying.
 * @return true for EMBEDDING_DEFAULT, and once the model has produced a
 *         vector for this use.
 */

bool embedding_loaded(const char *model, bool for_indexing);

/**
 * @brief Gives the embedding endpoint.
 *
 * @return SPEAR_EMBED_URL, else the first line of embedding_url_conf(),
 *         stripped: the base URL of a server answering /v1/embeddings. NULL
 *         when neither names one.
 */

const char *embedding_endpoint_url(void);

/**
 * @brief Computes vectors on the embedding endpoint, as the semantics say.
 *
 * The one place a vector is computed on this machine. The prefix is
 * prepended to every text, a text longer than "max_seq_length" tokens is
 * cut, the texts are sent "batch_size" at a time under the name "model",
 * and the vectors are scaled to unit length when "normalize" is true. The
 * endpoint must list the model under that name.
 *
 * @param texts      Texts to embed.
 * @param semantics  Dict as embedding_document_semantics() gives it.
 * @param progress   Whether to report the progress on the terminal.
 * @return One vector per text, in order; NULL with a pending error on
 *         failure.
 * @exception EmbeddingEndpointError when no endpoint is configured, it
 *            cannot be reached, answers an error, does not serve the model,
 *            or returns vectors that do not line up with the texts.
 * @exception KeyboardInterrupt when interrupted between two batches.
 */

VectorStoreVectors *embedding_endpoint_embed(const Strv *texts,
						      const sp_val *semantics, bool progress);

/**
 * @brief Gives the ssh destination indexing is offloaded to.
 *
 * SPEAR_EMBED_REMOTE wins when it is set, even empty, which disables the
 * offload here; else the first line of embedding_remote_conf(). Queries are
 * never sent there.
 *
 * @return The destination; NULL when none is configured.
 */

const char *embedding_remote_target(void);

/**
 * @brief Gives the extra ssh options of the offload.
 *
 * @return The words of SPEAR_EMBED_REMOTE_SSH_OPTS when it is set; else
 *         those of embedding_remote_conf() after its first line, with the
 *         environment variables expanded; else an empty vector.
 */

Strv *embedding_remote_ssh_opts(void);

/**
 * @brief Gives the ssh command line that reaches the offload host.
 *
 * @param target  user@host of the offload.
 * @return ssh, its options with a keepalive, then the target.
 */

Strv *embedding_remote_ssh(const char *target);

/**
 * @brief Gives the worker command to run on the remote host.
 *
 * SPEAR_EMBED_REMOTE_CMD, else the lines of embedding_remote_cmd_conf()
 * that are neither blank nor comments, split as a shell would. There is no
 * built-in default: where the worker lives is a property of the host.
 *
 * @return The argument vector; NULL without a pending error when nothing is
 *         configured, NULL with a pending error on failure.
 * @exception ValueError when the command has an unbalanced quote.
 */

Strv *embedding_remote_command(void);

/**
 * @brief Gathers everything the encoding of a corpus text needs.
 *
 * The answer to "what does this collection mean": the same values travel to
 * the remote worker and are applied on the endpoint here, so the two cannot
 * drift.
 *
 * @param model       Model identifier.
 * @param batch_size  Texts per batch.
 * @return A dict with, in this order, "model", "prefix" (the document
 *         prefix), "max_seq_length" (EMBEDDING_MAX_SEQ), "normalize" (true),
 *         "batch_size" and "trust_remote_code"; NULL with a pending error
 *         on failure.
 * @exception KeyError when the registry does not have the model.
 */

sp_val *embedding_document_semantics(const char *model, int64_t batch_size);

/**
 * @brief Builds one request for the remote worker.
 *
 * @param texts      Texts to embed.
 * @param semantics  Dict as embedding_document_semantics() gives it.
 * @return The JSON object as bytes: the semantics, then
 *         EMBED_PROTOCOL_VERSION_KEY and "texts".
 */

struct sp_bytes embedding_protocol_request(const Strv *texts, const sp_val *semantics);

/**
 * @brief Reads the vectors out of a worker's standard output.
 *
 * Refuses a header that is not a worker's, a version that is not ours, a
 * failure status, a body that arrived short and a count that does not line
 * up with the texts sent.
 *
 * @param raw       The worker's output: a JSON header line, then the vectors
 *                  as little-endian float32.
 * @param raw_len   Its length in bytes.
 * @param expected  Number of texts that were sent.
 * @param target    The ssh destination, for the messages.
 * @return The vectors; NULL with a pending error on failure.
 * @exception RemoteEmbeddingError for each of the refusals above.
 */

VectorStoreVectors *embedding_protocol_response(const uint8_t *raw, size_t raw_len,
							 int64_t expected, const char *target);

/**
 * @brief Sends texts to the remote worker and reads their vectors back.
 *
 * One ssh invocation per SPEAR_EMBED_REMOTE_BATCH texts (20000 by default),
 * so memory stays bounded on both ends and a long index reports progress.
 *
 * @param texts       Texts to embed.
 * @param model       Model identifier.
 * @param target      The ssh destination.
 * @param batch_size  Texts per batch on the worker.
 * @param progress    Whether to print the count embedded so far.
 * @return One vector per text, in order; NULL with a pending error on
 *         failure.
 * @exception RemoteEmbeddingError when the worker command is not configured,
 *            ssh cannot be run, the worker exits non-zero or its answer is
 *            refused.
 * @exception KeyError when the registry does not have the model.
 * @exception ValueError when SPEAR_EMBED_REMOTE_BATCH is not a number.
 */

VectorStoreVectors *embedding_embed_remote(const Strv *texts,
						    const char *model, const char *target,
						    int64_t batch_size, bool progress);

/**
 * @brief Computes corpus-side vectors.
 *
 * With a remote host configured the texts are embedded there, and a failure
 * is raised rather than recomputed here. Without one they are embedded on
 * the endpoint of this machine.
 *
 * @param texts       Texts to embed.
 * @param model       Model identifier; NULL for the active one.
 * @param batch_size  Texts per batch (EMBEDDING_BATCH_SIZE by default).
 * @param progress    Whether to report the progress on the terminal.
 * @return One vector per text, in order. NULL without a pending error for
 *         EMBEDDING_DEFAULT: the vector store embeds on its own. NULL with a
 *         pending error on failure.
 * @exception RemoteEmbeddingError as embedding_embed_remote().
 * @exception EmbeddingEndpointError as embedding_endpoint_embed().
 * @exception KeyError when the registry does not have the model.
 */

VectorStoreVectors *embedding_embed_documents(const Strv *texts,
						       const char *model, int64_t batch_size,
						       bool progress);

/**
 * @brief Computes the query-side vector of one text.
 *
 * Never offloaded, whatever the configuration: one sentence per turn costs
 * less to embed here than to send.
 *
 * @param text   The query.
 * @param model  Model identifier; NULL for the active one.
 * @param dim    Receives the number of components.
 * @return The vector, of unit length. NULL without a pending error for
 *         EMBEDDING_DEFAULT. NULL with a pending error on failure.
 * @exception EmbeddingEndpointError as embedding_endpoint_embed().
 * @exception KeyError when the registry does not have the model.
 */

float *embedding_embed_query(const char *text, const char *model, size_t *dim);

/**
 * @brief Creates a collection, stamping the model into its metadata.
 *
 * @param client  Vector store.
 * @param name    Collection name.
 * @param model   Model identifier; NULL for the active one.
 * @return The collection, with the cosine distance and EMBEDDING_MODEL_KEY
 *         in its metadata; NULL with a pending error on failure.
 * @exception InternalError when the collection exists.
 * @exception InvalidArgumentError when the name is refused.
 */

VectorCollection *embedding_create_collection(VectorStore *client,
						      const char *name, const char *model);

/**
 * @brief Gives the model a collection was indexed with.
 *
 * @param collection  Collection.
 * @return The model stamped in its metadata; EMBEDDING_DEFAULT when the key
 *         is missing or the metadata cannot be read.
 */

const char *embedding_collection_model(const VectorCollection *collection);

/**
 * @brief Creates a working collection beside `name`, which stays untouched.
 *
 * A crash while indexing therefore leaves the live index intact. A working
 * collection left by an aborted run is deleted first.
 *
 * @param client  Vector store.
 * @param name    Name of the live collection.
 * @param model   Model identifier; NULL for the active one.
 * @return The empty working collection, named `name` followed by
 *         EMBEDDING_STAGING_SUFFIX; NULL with a pending error on failure.
 * @exception InvalidArgumentError when the name is refused.
 */

VectorCollection *embedding_staged_collection(VectorStore *client,
						      const char *name, const char *model);

/**
 * @brief Swaps the working collection onto its final name.
 *
 * To be called only once indexing has run to completion. The live
 * collection, when there is one, is deleted first.
 *
 * @param client  Vector store.
 * @param name    Name of the live collection.
 * @return The collection, now named `name`; NULL with a pending error on
 *         failure.
 * @exception NotFoundError when there is no working collection.
 */

VectorCollection *embedding_commit_staged(VectorStore *client, const char *name);

/**
 * @brief Entry point of spear-chat setup embed-check.
 *
 *     spear-chat setup embed-check MODEL LAUNCHER
 *
 * Proves a worker end to end, as the runtime bootstrap does: LAUNCHER gets
 * one short text in MODEL's document semantics over the real protocol, and
 * the answer is printed as "dim <D> count <N>". A failure is one line too:
 * "worker exit <status>: <diagnosis>", or the error. The launcher is given
 * 900 seconds, which covers loading the model on a cold cache.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 when vectors came back, 1 otherwise, 2 on a usage error.
 */

int embedding_check_main(int argc, char **argv);

#endif
