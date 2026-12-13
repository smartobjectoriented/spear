/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Benchmarks for workspace knowledge exposure.
 *
 *   tokens     what a turn is shown of 5, 10, 25, 50 and 100 records: every
 *              record in full, against the selection (whole when small, an
 *              index when not), and the cost of one record shown on demand
 *   discovery  whether a model picks the record a request needs from an index
 *              of 10, 25, 50 and 100; the requests avoid the records'
 *              subjects, so the index has to be read rather than matched
 *   latency    opening the store, querying a workspace, checking its sources,
 *              rendering, showing one record and writing one
 *
 * The records are invented; they describe no real project.
 */

#ifndef EVAL_KNOWLEDGE_KNOWLEDGE_BENCH_H
#define EVAL_KNOWLEDGE_KNOWLEDGE_BENCH_H

#include <common/sp.h>
#include <client/state/workspace_knowledge.h>

/**
 * @brief Counts the tokens of a text.
 *
 * @param ctx   Context returned with the function by knowledge_bench_counter().
 * @param text  The text.
 * @return The count; -1 with a pending error on failure.
 */

typedef int64_t (*knowledge_bench_count_fn)(void *ctx, const char *text);

/**
 * @brief One invented fact the first records of a bench store are made from.
 */

struct knowledge_bench_fact {
	enum kind kind;
	const char *subject;
	const char *statement;
};

/**
 * @brief One discovery case: a request and the fact that answers it.
 */

struct knowledge_bench_case {
	const char *question; /**< Worded to avoid the fact's subject. */
	int64_t target;       /**< Index of the fact in knowledge_bench_facts(). */
};

/**
 * @brief Gives the directory of this bench in the application tree.
 *
 * @return The directory, two levels below the application directory.
 */

const char *knowledge_bench_here(void);

/**
 * @brief Gives the ten invented facts.
 *
 * @return The shared table (struct knowledge_bench_fact *); not to be modified.
 */

const struct sp_vec *knowledge_bench_facts(void);

/**
 * @brief Gives the labelled discovery cases, one per fact.
 *
 * @return The shared table (struct knowledge_bench_case *); not to be modified.
 */

const struct sp_vec *knowledge_bench_cases(void);

/**
 * @brief Fills a workspace of a store with user-confirmed records.
 *
 * The facts come first; past them, a record is a project fact about an
 * invented module numbered by its index.
 *
 * @param store      Store to write into.
 * @param workspace  Workspace identifier.
 * @param size       Number of records to add.
 * @return The records as stored (struct record *), in order; NULL with a
 *         pending error on failure.
 * @exception KnowledgeError when the store refuses a record.
 */

struct sp_vec *knowledge_bench_records(struct knowledge_store *store, const char *workspace,
				       int64_t size);

/**
 * @brief Chooses how tokens are counted.
 *
 * @param url  Base URL of a model server whose /tokenize endpoint counts;
 *             NULL or "" for the harness's own estimate.
 * @param ctx  Receives the context to pass to the function returned.
 * @return The counting function. The endpoint variant raises what the HTTP
 *         request raises, and KeyError when the answer holds no "tokens".
 */

knowledge_bench_count_fn knowledge_bench_counter(const char *url, void **ctx);

/**
 * @brief Prints what each store size costs in full, selected, and with one record shown.
 *
 * @param url  As knowledge_bench_counter().
 * @return 0; -1 with a pending error on failure.
 */

int knowledge_bench_tokens_bench(const char *url);

/**
 * @brief Asks a model one question, deterministically, for a short answer.
 *
 * @param url       Base URL of an OpenAI-compatible server.
 * @param name      Model name.
 * @param system    System prompt.
 * @param question  User message.
 * @return The answer's text, "" when the model gave none; NULL with a
 *         pending error when the request fails or its answer is malformed.
 */

char *knowledge_bench_ask(const char *url, const char *name, const char *system,
			  const char *question);

/**
 * @brief Prints how often a model picks the right record from an index.
 *
 * For 10, 25, 50 and 100 records, the index is forced whatever the size:
 * what is measured is whether the index alone leads to the right record.
 * Mistakes are listed by subject.
 *
 * @param url    Base URL of an OpenAI-compatible server.
 * @param name   Model name.
 * @param chars  Characters of the statement an index line carries.
 * @return 0; -1 with a pending error on failure.
 */

int knowledge_bench_discovery_bench(const char *url, const char *name, int64_t chars);

/**
 * @brief Prints the median and maximum latency of the store operations.
 *
 * Five runs on a store of 120 records, 20 of them bound to a file: open,
 * query, stale check, render, detail, write. Each run leaves its temporary
 * directory behind.
 *
 * @return 0; -1 with a pending error on failure.
 */

int knowledge_bench_latency_bench(void);

/**
 * @brief Entry point of the knowledge benches.
 *
 * Arguments: tokens [--tokenize URL], discovery --model URL
 * [--model-name NAME] [--chars N], or latency.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 2 on a usage error, 1 when the bench fails.
 */

int knowledge_bench_main(int argc, char **argv);

#endif
