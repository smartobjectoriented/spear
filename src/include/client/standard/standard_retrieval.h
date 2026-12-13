/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic lexical and vector retrieval over canonical standard units.
 *
 * The lexical side is BM25 over an index rebuilt from the corpus; the vector
 * side is optional and, when it cannot be used, retrieval falls back to
 * lexical and says so. Hybrid mode fuses the two rankings by reciprocal rank.
 * A bounded number of resolved cross references, then of structural
 * companions, are appended after the primary hits and never in front of them.
 *
 * struct standard_retrieval_policy and its standard_retrieval_policy_new(),
 * _fingerprint() and _to_val() are declared here; the functions of
 * standard/standard_retrieval_policy.h share the prefix and are unrelated.
 */

#ifndef STANDARD_STANDARD_RETRIEVAL_H
#define STANDARD_STANDARD_RETRIEVAL_H

#include <common/sp.h>
#include <client/standard/standard_progress.h>

struct standard_store;
struct standard_index_manifest;
struct standard_citation;
struct local_standard_embedder;
struct completion;

/** @brief Version of the lexical indexer, bound into the index fingerprint. */

#define STANDARD_RETRIEVAL_INDEXER_VERSION "standard-bm25-v1"

/**
 * @brief Gives the tokenizer's configuration, as the index records it.
 *
 * @return A fresh dict: {"name": "casefold-alnum-compound", "version": 1}.
 */

sp_val *standard_retrieval_tokenizer_config(void);

/**
 * @brief What evidence completion did after retrieval.
 *
 * Completion is a stage after retrieval, not a retrieval mode: it never
 * reorders or displaces a primary hit, so it is reported apart from the
 * capability below.
 */

#define STANDARD_RETRIEVAL_STRUCTURAL_COMPLETION "STRUCTURAL_COMPLETION"
#define STANDARD_RETRIEVAL_NO_COMPLETION "NONE"

/**
 * @brief What retrieval a run actually had, as opposed to what it asked for.
 *
 * A fallback alone does not say what was lost: asking for hybrid on a store
 * with no vector index, and asking for vector on the same store, would
 * otherwise read the same.
 */

#define STANDARD_RETRIEVAL_HYBRID_LEXICAL_VECTOR "HYBRID_LEXICAL_VECTOR"
#define STANDARD_RETRIEVAL_LEXICAL_ONLY "LEXICAL_ONLY"
#define STANDARD_RETRIEVAL_HYBRID_DEGRADED_NO_VECTOR "HYBRID_DEGRADED_NO_VECTOR"
#define STANDARD_RETRIEVAL_VECTOR_ONLY "VECTOR_ONLY"
#define STANDARD_RETRIEVAL_EXACT_SOURCE "EXACT_SOURCE"

/** @brief The numbers a search is run with. */

struct standard_retrieval_policy {
	int64_t lexical_candidate_count;
	int64_t vector_candidate_count;
	int64_t final_top_k;
	int64_t rrf_constant;
	int64_t neighbor_context_size;
	int64_t cross_reference_expansion_limit;
	const char *version;
};

/**
 * @brief Creates the default policy.
 *
 * @return 20 lexical and 20 vector candidates, 5 final results, a fusion
 *         constant of 60, 1 neighbour of context, 2 expanded cross references
 *         and the version "standard-retrieval-policy-v1".
 */

struct standard_retrieval_policy *standard_retrieval_policy_new(void);

/**
 * @brief Serializes a policy.
 *
 * @param self  Policy.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_retrieval_policy_to_val(const struct standard_retrieval_policy *self);

/**
 * @brief Identifies a policy by its content.
 *
 * @param self  Policy.
 * @return SHA-256, in hex, of the canonical JSON of the policy's fields.
 */

char *standard_retrieval_policy_fingerprint(const struct standard_retrieval_policy *self);

/**
 * @brief Splits text into index terms.
 *
 * A term is a run of ASCII letters and digits, optionally continued through
 * single '.', '_', '/' or '-' joiners, case-folded.
 *
 * @param text  Text to split; NULL reads as "".
 * @return The terms, in reading order.
 */

struct sp_strv *standard_retrieval_tokenize(const char *text);

/** @brief Options of standard_retrieval_rebuild_lexical_index(). */

struct standard_retrieval_rebuild_lexical_index_opts {
	const char *indexer_version;             /**< NULL: STANDARD_RETRIEVAL_INDEXER_VERSION. */
	const char *created_at;                  /**< NULL: now, UTC, to the second. */
	standard_progress_fn progress;           /**< NULL: nothing is reported. */
	void *progress_ctx;                      /**< Passed back to `progress`. */
};

/**
 * @brief Rebuilds the BM25 index of one revision from its canonical corpus.
 *
 * Only retrievable units are indexed: page furniture and contents entries
 * stay in the corpus for provenance, but they are navigation. Each unit is
 * indexed by its section, its heading path, the structural context the
 * vector side also indexes, and its text.
 *
 * @param store        Store holding the corpus; the index is saved into it.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @param opts         Options; NULL for the defaults.
 * @return The manifest of the saved index; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus does not verify or has no
 *            retrievable unit.
 */

struct standard_index_manifest *standard_retrieval_rebuild_lexical_index(
	struct standard_store *store, const char *standard_id, const char *revision,
	const struct standard_retrieval_rebuild_lexical_index_opts *opts);

/** @brief One hit of a search, with how it was reached. */

struct standard_search_result {
	const char *source_id;
	const char *standard_id;
	const char *revision;
	const char *section;                  /**< NULL when the unit has no section. */
	int64_t page;
	struct sp_strv *heading_path;
	const char *content_type;
	const char *modality;
	const char *snippet;
	double score;
	int64_t rank;
	const char *parent_source_id;         /**< NULL when the unit has no parent. */
	sp_val *lexical_rank;                 /**< Int, or NULL when not ranked lexically. */
	sp_val *vector_rank;                  /**< Int, or NULL when not ranked by vector. */
	sp_val *fused_rank;                   /**< Int, or NULL outside a hybrid ranking. */
	const char *match_reason;
	bool exact_section_match;
	bool exact_term_match;
	const char *referenced_from;          /**< Source that led here, or NULL. */
	const char *cross_reference_relation; /**< "direct_one_hop", or NULL. */
	sp_val *lexical_score;                /**< Float, or NULL when not scored lexically. */
	sp_val *vector_score;                 /**< Float, or NULL when not scored by vector. */
};

/**
 * @brief Creates an empty search result.
 *
 * @return A zeroed result with an empty heading path and the match reason
 *         "lexical".
 */

struct standard_search_result *standard_search_result_new(void);

/**
 * @brief Serializes a search result.
 *
 * @param self  Search result.
 * @return A dict with one key per field, in the order a tool reports them.
 */

sp_val *standard_search_result_to_val(const struct standard_search_result *self);

/** @brief The results of one search, and a record of how it was retrieved. */

struct standard_search_response {
	struct sp_vec *results;                      /**< struct standard_search_result *. */
	const char *retrieval_mode_requested;
	const char *retrieval_mode_used;
	int64_t lexical_candidate_count;
	int64_t vector_candidate_count;
	struct sp_strv *expanded_cross_reference_ids;
	const char *retrieval_fingerprint;
	const char *retrieval_capability;            /**< One of the capability names. */
	const char *evidence_completion;             /**< One of the completion names. */
	int64_t completion_budget;
};

/**
 * @brief Creates an empty search response.
 *
 * @return A zeroed response with no results, no expanded references, an empty
 *         capability and STANDARD_RETRIEVAL_NO_COMPLETION.
 */

struct standard_search_response *standard_search_response_new(void);

/** @brief Search, fetch and cite against the standards of one store. */

struct standard_retrieval {
	struct standard_store *store;
	struct local_standard_embedder *embedder;       /**< NULL: no vector search. */
	struct standard_retrieval_policy *policy;
	struct standard_search_response *last_response; /**< NULL before the first search. */

	/**
	 * Dict of query term to the list of corpus-native family terms it
	 * brought in: the record a diagnosis needs and the answer never sees.
	 */

	sp_val *last_expansion;
	struct completion *completion;                  /**< Internal; built on first use. */
	const char *completion_key;                     /**< Internal; standard and revision it was built for. */
};

/**
 * @brief Creates a retrieval over a store.
 *
 * @param store     Store to search.
 * @param embedder  Embedder of the vector side; NULL to search lexically only.
 * @param policy    Numbers to search with; NULL for the default policy.
 * @return The retrieval.
 */

struct standard_retrieval *standard_retrieval_new(struct standard_store *store,
						  struct local_standard_embedder *embedder,
						  struct standard_retrieval_policy *policy);

/**
 * @brief Options of standard_retrieval_search_response() and standard_retrieval_search().
 *
 * A zeroed struct holds the defaults.
 */

struct standard_retrieval_search_opts {
	const char *section;             /**< Only this section; NULL: any. */
	sp_val *limit;                   /**< Int from 1 to 20; NULL: the policy's final_top_k. */
	const char *mode;                /**< "lexical", "vector" or "hybrid"; NULL: "hybrid". */
	sp_val *expand_cross_references; /**< Bool; NULL: true. */
};

/**
 * @brief Retrieves against the bound standard, and records how it was retrieved.
 *
 * A query that is exactly a source identifier is a direct lookup and skips
 * scoring. A query that names a section ranks that section first. The
 * response is also kept in `last_response`.
 *
 * @param self         Retrieval.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @param query        What to search for.
 * @param opts         Options; NULL for the defaults.
 * @return The response; NULL with a pending error on failure.
 * @exception ValueError when the query is blank, or the limit or the mode is invalid.
 * @exception StandardStoreError when the store cannot serve the revision, the
 *            lexical index or the source a direct lookup names.
 */

struct standard_search_response *
standard_retrieval_search_response(struct standard_retrieval *self, const char *standard_id,
				   const char *revision, const char *query,
				   const struct standard_retrieval_search_opts *opts);

/**
 * @brief Retrieves against the bound standard and gives the results alone.
 *
 * @param self         Retrieval.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @param query        What to search for.
 * @param opts         Options; NULL for the defaults.
 * @return Vector of struct standard_search_result *, by rank; NULL with a
 *         pending error on failure.
 * @exception ValueError when the query is blank, or the limit or the mode is invalid.
 * @exception StandardStoreError as standard_retrieval_search_response().
 */

struct sp_vec *standard_retrieval_search(struct standard_retrieval *self,
					 const char *standard_id, const char *revision,
					 const char *query,
					 const struct standard_retrieval_search_opts *opts);

/**
 * @brief Reads one unit in full, with what surrounds it.
 *
 * Every unit handed back carries the citation it would be cited by, rendered,
 * under "citation_rendered"; a unit whose identity will not make a citation
 * is returned without one.
 *
 * @param self            Retrieval.
 * @param standard_id     Identifier of the standard.
 * @param revision        Revision of the standard.
 * @param source_id       Unit to read.
 * @param include_parent  Whether the parent unit is read too; true by default.
 * @param neighbor_limit  Units taken on each side, kept when they share the
 *                        unit's section; 1 by default.
 * @return A dict with "unit", "parent" (None when absent), "neighbors",
 *         "resolved_cross_references", "unresolved_cross_references" and
 *         "citation"; NULL with a pending error on failure.
 * @exception StandardStoreError when the source does not resolve.
 */

sp_val *standard_retrieval_fetch(struct standard_retrieval *self, const char *standard_id,
				 const char *revision, const char *source_id,
				 bool include_parent, int64_t neighbor_limit);

/**
 * @brief Builds the citation of one unit.
 *
 * @param self         Retrieval.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @param source_id    Unit to cite.
 * @return The citation; NULL with a pending error on failure.
 * @exception StandardStoreError when the source does not resolve.
 * @exception StandardSchemaError when the unit's identity does not make a citation.
 */

struct standard_citation *standard_retrieval_cite(struct standard_retrieval *self,
						  const char *standard_id, const char *revision,
						  const char *source_id);

#endif
