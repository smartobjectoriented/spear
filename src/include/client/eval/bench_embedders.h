/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Embedder bake-off, measured on the retrieval question set.
 *
 * The question set and the source collection describe one tree and are
 * supplied by its owner: SPEAR_EVAL_QUESTIONS and SPEAR_EVAL_COLLECTION.
 *
 * The chunks already indexed in that collection are embedded again, rather
 * than the tree being walked again: the chunking is then strictly identical
 * from one candidate to the next, so the embedder is measured and nothing
 * else. Results go into `bench_<tag>` collections; production is never
 * touched.
 *
 * Asymmetric prefixes are declared per model: applying them on the wrong
 * side costs several points of recall.
 */

#ifndef EVAL_BENCH_EMBEDDERS_H
#define EVAL_BENCH_EMBEDDERS_H

#include <common/sp.h>

class VectorCollection;

/**
 * @brief How one candidate embedder is driven.
 */

struct bench_embedders_model {
	const char *doc_prefix;   /**< Prepended to every chunk before embedding. */
	const char *query_prefix; /**< Prepended to every question. A functional value
				   *   fed to the model, kept verbatim. */
	bool trust_remote_code;   /**< The model ships its own loading code. */
};

/**
 * @brief Gives the directory this bench keeps its result file in.
 *
 * @return The eval directory of the application tree.
 */

const char *bench_embedders_here(void);

/**
 * @brief Gives the collection whose chunks are embedded again.
 *
 * @return SPEAR_EVAL_COLLECTION as first read, "" when unset.
 */

const char *bench_embedders_source(void);

/**
 * @brief Gives the file of the question set.
 *
 * @return SPEAR_EVAL_QUESTIONS as first read, "" when unset.
 */

const char *bench_embedders_questions(void);

/**
 * @brief Gives the file the scores of every candidate accumulate in.
 *
 * @return bench_results.json under bench_embedders_here().
 */

const char *bench_embedders_results(void);

/**
 * @brief Gives the candidates, the reference EMBEDDING_DEFAULT ("store-default") first.
 *
 * @return The shared table, model name -> struct bench_embedders_model *;
 *         not to be modified.
 */

const Map *bench_embedders_models(void);

/**
 * @brief Derives the collection suffix of a model.
 *
 * @param model  Model name.
 * @return The name in lower case, every run of characters other than a-z and
 *         0-9 replaced by one dash, without leading or trailing dash, cut to
 *         40 characters.
 */

char *bench_embedders_tag(const char *model);

/**
 * @brief Reads every chunk of the source collection.
 *
 * @param ids        Receives the chunk identifiers.
 * @param documents  Receives the chunk texts, in the same order.
 * @param metadatas  Receives the list of the chunks' metadata dicts.
 * @return 0; -1 with a pending error when the collection cannot be read.
 */

int bench_embedders_source_chunks(Strv **ids, Strv **documents,
				  sp_val **metadatas);

/**
 * @brief Creates `bench_<tag>` with the candidate's embeddings.
 *
 * The reference model is already indexed: its collection is the source one
 * and nothing is built. For another model, an existing bench collection of
 * that name is replaced; chunks are added by batches of 500 under the cosine
 * metric.
 *
 * @param model    A key of bench_embedders_models().
 * @param seconds  Receives the time spent embedding, 0 for the reference.
 * @return The name of the collection to score; NULL with a pending error on
 *         failure.
 * @exception KeyError when the model is not a candidate.
 */

const char *bench_embedders_build(const char *model, double *seconds);

/**
 * @brief Retrieves for one question, on a supplied query vector.
 *
 * Follows the session's retrieval on one collection, but with the candidate's
 * query vector: the candidate is not the collection's embedding function.
 * With `hybrid`, the lexical hits of the query's identifier terms are fused
 * with the dense ranking. Chunks are counted against the context budget the
 * way a turn does, a chunk that would exceed it being skipped.
 *
 * @param col     Collection to search.
 * @param qvec    Query vector; NULL to let the collection embed the query.
 * @param dim     Number of components of `qvec`.
 * @param query   The question.
 * @param hybrid  Whether to add the lexical rankings.
 * @return The file paths of the chunks that fit in the context; NULL with a
 *         pending error on failure.
 */

Set *bench_embedders_retrieve(VectorCollection *col, const float *qvec,
					size_t dim, const char *query, bool hybrid);

/**
 * @brief Scores a candidate on the question set, dense then hybrid.
 *
 * @param model      A key of bench_embedders_models().
 * @param coll_name  Collection holding its embeddings.
 * @return {"dense": {...}, "hybrid": {...}}, each with the recall per
 *         question kind, "global" and "ms" per question; NULL with a pending
 *         error on failure.
 * @exception KeyError when the model is not a candidate.
 * @exception OSError when the question set cannot be read.
 * @exception JSONDecodeError when it is not JSON.
 */

sp_val *bench_embedders_score(const char *model, const char *coll_name);

/**
 * @brief Prints the summary tables of the accumulated results.
 *
 * One table per mode, best global recall first. Says so when there is no
 * result file yet.
 *
 * @return 0; -1 with a pending error when the result file cannot be read.
 */

int bench_embedders_report(void);

/**
 * @brief Entry point of the bake-off.
 *
 * Without argument or with --list, prints the candidates; --report prints
 * the summary tables; MODEL builds and scores one candidate and records it;
 * with --rescore, replays the questions without embedding the chunks again.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 1 when the model is unknown or the question set or
 *         collection is not named.
 */

int bench_embedders_main(int argc, char **argv);

#endif
