/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Benchmarks for external capability exposure.
 *
 *   tokens     the model-visible cost of a family of 5, 10, 25 and 50
 *              capabilities: every schema up front, against the index, and
 *              the index after one capability has been described
 *   discovery  whether a model picks the right capability from an index of
 *              10, 25 and 50 (the catalog's cases), asked which one it would
 *              describe first
 *   latency    connecting to, listing, describing and invoking a provider
 *              (the synthetic MCP server of the tests), cold and cached
 */

#ifndef EVAL_CAPABILITIES_CAPABILITIES_BENCH_H
#define EVAL_CAPABILITIES_CAPABILITIES_BENCH_H

#include <common/sp.h>

class CapabilitiesBench;
class ProviderConfig;

/**
 * @brief Counts the tokens of a text.
 *
 * @param ctx   Context returned with the function by CapabilitiesBench::counter().
 * @param text  The text.
 * @return The count; -1 with a pending error on failure.
 */

typedef int64_t (*capabilities_bench_count_fn)(void *ctx, const char *text);

/**
 * @brief Number of entries of capabilities_bench_sizes.
 */

#define CAPABILITIES_BENCH_SIZES_LEN 4

/**
 * @brief Family sizes the token bench measures: 5, 10, 25 and 50.
 */

extern const int64_t capabilities_bench_sizes[CAPABILITIES_BENCH_SIZES_LEN];

/**
 * @brief Benchmarks for external capability exposure.
 */

class CapabilitiesBench {
public:
	/**
	 * @brief Gives the directory of this bench in the application tree.
	 *
	 * @return The directory, two levels below the application directory.
	 */

	static const char *here(void);

	/**
	 * @brief Gives the provider every catalog tool is attributed to.
	 *
	 * @return The shared configuration: provider "ops" over stdio, with every
	 *         catalog tool declared read-only.
	 */

	static const ProviderConfig *provider(void);

	/**
	 * @brief Builds the capabilities of the first tools of the catalog.
	 *
	 * @param size  Number of tools taken from the head of the catalog.
	 * @return The capabilities (CapabilitiesCapability *), provenance
	 *         "catalog"; NULL with a pending error on failure.
	 * @exception CapabilityError when a declaration's schema is not an object schema.
	 */

	static Vec *family(int64_t size);

	/**
	 * @brief Chooses how tokens are counted.
	 *
	 * @param url  Base URL of a model server whose /tokenize endpoint counts;
	 *             NULL or "" for the harness's own estimate.
	 * @param ctx  Receives the context to pass to the function returned.
	 * @return The counting function. The endpoint variant raises what the HTTP
	 *         request raises, and KeyError when the answer holds no "tokens".
	 */

	static capabilities_bench_count_fn counter(const char *url, void **ctx);

	/**
	 * @brief Prints the token cost of each family size under both exposures.
	 *
	 * @param url  As CapabilitiesBench::counter().
	 * @return 0; -1 with a pending error on failure.
	 */

	static int tokens_bench(const char *url);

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

	static char *ask(const char *url, const char *name, const char *system,
			 const char *question);

	/**
	 * @brief Prints how often a model picks the right capability from an index.
	 *
	 * For 10, 25 and 50 capabilities, every catalog case is asked; the answer is
	 * scored as the gateway would resolve it: a full id, or a bare name taken to
	 * belong to the bench provider. Mistakes are listed.
	 *
	 * @param url   Base URL of an OpenAI-compatible server.
	 * @param name  Model name.
	 * @return 0; -1 with a pending error on failure.
	 */

	static int discovery_bench(const char *url, const char *name);

	/**
	 * @brief Prints the median and maximum latency of the provider operations.
	 *
	 * Five runs against the synthetic MCP server with fifty tools: connect and
	 * list, cached list, describe, invoke.
	 *
	 * @return 0; -1 with a pending error on failure.
	 */

	static int latency_bench(void);

	/**
	 * @brief Entry point of the capability benches.
	 *
	 * Arguments: tokens [--tokenize URL], discovery --model URL
	 * [--model-name NAME], or latency.
	 *
	 * @param argc  Number of arguments, program name included.
	 * @param argv  The arguments.
	 * @return 0 on success, 2 on a usage error, 1 when the bench fails.
	 */

	static int main(int argc, char **argv);
};

#endif
