/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic lexical and vector retrieval over canonical standard units:
 * BM25 over an index rebuilt from the corpus, an optional vector side that
 * falls back to lexical and says so, reciprocal-rank fusion between them, and
 * a bounded number of cross references and companions appended after the
 * primary hits.
 */

#include <client/standard/standard_retrieval.h>

#include <math.h>
#include <stdlib.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/standard/standard_evidence_completion.h>
#include <client/standard/standard_progress.h>
#include <client/standard/standard_query_expansion.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_vector_index.h>
#include <client/standard/vector_matrix.h>

/** How much of a unit a search hit shows before saying it was cut. */

#define SNIPPET_CHARS 497

/**
 * @brief Gives the pattern of an index term.
 *
 * @return The compiled pattern.
 */

static struct sp_re *token_pattern(void)
{
	return sp_re_compile("[A-Za-z0-9]+(?:[._/-][A-Za-z0-9]+)*", 0);
}

/**
 * @brief Gives the pattern of a query that names a section.
 *
 * A part letter is allowed: lettered documents number D24.2.67, not 24.2.67.
 *
 * @return The compiled pattern.
 */

static struct sp_re *section_query(void)
{
	return sp_re_compile("^\\s*(?:section|\xc2\xa7)?\\s*([A-Z]?\\d+(?:\\.\\d+)+)\\s*$", SP_RE_I);
}

/**
 * @brief Gives the pattern of a query that is exactly a source identifier.
 *
 * @return The compiled pattern.
 */

static struct sp_re *source_query(void)
{
	return sp_re_compile("^std-[0-9a-f]{32}$", 0);
}

/** @brief One scored candidate of a ranking. */

struct scored {
	double score;
	const char *source_id;
};

/** @brief One appended hit: a cross reference or a companion. */

struct appended {
	double score;
	const char *source_id;
	const char *referenced_from;
};

/**
 * @brief Creates a scored candidate.
 *
 * @param score      Its score.
 * @param source_id  Its unit.
 * @return The candidate.
 */

static struct scored *scored_new(double score, const char *source_id)
{
	struct scored *item = SP_NEW(struct scored);

	item->score = score;
	item->source_id = source_id;

	return item;
}

/**
 * @brief Orders candidates by falling score, then by source identifier.
 *
 * @param a    First candidate.
 * @param b    Second candidate.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_scored(const void *a, const void *b, void *ctx)
{
	const struct scored *x = static_cast<const struct scored*>(a), *y = static_cast<const struct scored*>(b);

	if (x->score != y->score)
		return x->score > y->score ? -1 : 1;

	return strcmp(x->source_id, y->source_id);
}

/**
 * @brief Rounds a number to a count of decimals, halves to even on its exact value.
 *
 * @param value     Number to round.
 * @param decimals  Decimals to keep.
 * @return The nearest double to the rounded decimal.
 */

static double round_to(double value, int decimals)
{
	if (!isfinite(value))
		return value;

	return strtod(sp_fmt("%.*f", decimals, value), NULL);
}

/**
 * @brief Compares two sections, an absent section matching only another.
 *
 * @param a  First section, or NULL.
 * @param b  Second section, or NULL.
 * @return true when both are absent or both hold the same text.
 */

static bool same_section(const char *a, const char *b)
{
	if (!a || !b)
		return a == b;

	return strcmp(a, b) == 0;
}

/**
 * @brief Indexes the units of a revision by source identifier.
 *
 * @param units  Vector of struct standard_document_unit *.
 * @return Source id to struct standard_document_unit *.
 */

static struct sp_map *units_by_id(const struct sp_vec *units)
{
	struct sp_map *map = sp_map_new();
	size_t i;

	for (i = 0; i < units->len; i++) {
		struct standard_document_unit *unit = static_cast<struct standard_document_unit*>(units->items[i]);

		sp_map_set(map, unit->source_id, unit);
	}

	return map;
}

/**
 * @brief Looks a unit up by source identifier.
 *
 * @param units      Source id to struct standard_document_unit *.
 * @param source_id  Unit wanted.
 * @return The unit; NULL with a pending error when it is not there.
 * @exception KeyError when no unit has that identifier.
 */

static struct standard_document_unit *unit_at(const struct sp_map *units, const char *source_id)
{
	struct standard_document_unit *unit = static_cast<struct standard_document_unit*>(sp_map_get(units, source_id));

	if (!unit)
		return static_cast<struct standard_document_unit*>(sp_raise(&KeyError, "%s", sp_repr(source_id)));

	return unit;
}

/**
 * @brief Gives the section a query names, if it names one.
 *
 * @param query  The query.
 * @return The section in upper case, or NULL.
 */

static const char *exact_section_of(const char *query)
{
	struct sp_match *match = sp_re_match(section_query(), query);

	return match ? sp_upper(sp_match_group(match, 1)) : NULL;
}

/**
 * @brief Gives the tokenizer's configuration, as the index records it.
 *
 * @return A fresh dict: {"name": "casefold-alnum-compound", "version": 1}.
 */

sp_val *standard_retrieval_tokenizer_config(void)
{
	return spv_dict_of("name", spv_str("casefold-alnum-compound"), "version", spv_int(1),
			   NULL);
}

/**
 * @brief Creates the default policy.
 *
 * @return 20 lexical and 20 vector candidates, 5 final results, a fusion
 *         constant of 60, 1 neighbour of context, 2 expanded cross references
 *         and the version "standard-retrieval-policy-v1".
 */

struct standard_retrieval_policy *standard_retrieval_policy_new(void)
{
	struct standard_retrieval_policy *self = SP_NEW(struct standard_retrieval_policy);

	self->lexical_candidate_count = 20;
	self->vector_candidate_count = 20;
	self->final_top_k = 5;
	self->rrf_constant = 60;
	self->neighbor_context_size = 1;
	self->cross_reference_expansion_limit = 2;
	self->version = "standard-retrieval-policy-v1";

	return self;
}

/**
 * @brief Serializes a policy.
 *
 * @param self  Policy.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_retrieval_policy_to_val(const struct standard_retrieval_policy *self)
{
	return spv_dict_of("lexical_candidate_count", spv_int(self->lexical_candidate_count),
			   "vector_candidate_count", spv_int(self->vector_candidate_count),
			   "final_top_k", spv_int(self->final_top_k),
			   "rrf_constant", spv_int(self->rrf_constant),
			   "neighbor_context_size", spv_int(self->neighbor_context_size),
			   "cross_reference_expansion_limit",
			   spv_int(self->cross_reference_expansion_limit),
			   "version", spv_str(self->version), NULL);
}

/**
 * @brief Identifies a policy by its content.
 *
 * @param self  Policy.
 * @return SHA-256, in hex, of the canonical JSON of the policy's fields.
 */

char *standard_retrieval_policy_fingerprint(const struct standard_retrieval_policy *self)
{
	return standard_schema_sha256_json(standard_retrieval_policy_to_val(self));
}

/**
 * @brief Splits text into index terms.
 *
 * A term is a run of ASCII letters and digits, optionally continued through
 * single '.', '_', '/' or '-' joiners, case-folded.
 *
 * @param text  Text to split; NULL reads as "".
 * @return The terms, in reading order.
 */

struct sp_strv *standard_retrieval_tokenize(const char *text)
{
	struct sp_strv *tokens = sp_strv_new();
	struct sp_vec *matches = sp_re_finditer(token_pattern(), sp_or(text, ""));
	size_t i;

	for (i = 0; matches && i < matches->len; i++)
		sp_strv_push(tokens, sp_casefold(sp_match_group(static_cast<const struct sp_match*>(matches->items[i]), 0)));

	return tokens;
}

/**
 * @brief Gives a dict whose keys are those of another, sorted.
 *
 * @param d  Dict to copy.
 * @return A new dict with the same entries in code-point order of the keys.
 */

static sp_val *sorted_dict(const sp_val *d)
{
	struct sp_strv *keys = sp_strv_sorted(spv_keys(d));
	sp_val *out = spv_dict();
	size_t i;

	for (i = 0; i < keys->len; i++)
		spv_set(out, keys->items[i], spv_get(d, keys->items[i]));

	return out;
}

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
	const struct standard_retrieval_rebuild_lexical_index_opts *opts)
{
	struct standard_retrieval_rebuild_lexical_index_opts defaults = { 0 };
	const char *indexer_version, *created_at;
	struct standard_ingestion_manifest *source;
	struct standard_index_manifest *manifest;
	struct sp_vec *all, *units;
	sp_val *documents, *document_frequency, *index, *sorted_frequency;
	char *config_fingerprint, *fingerprint;
	int64_t total_length = 0;
	size_t i, j;

	if (!opts)
		opts = &defaults;

	indexer_version = opts->indexer_version ? opts->indexer_version
						: STANDARD_RETRIEVAL_INDEXER_VERSION;
	standard_progress_report(opts->progress, opts->progress_ctx, "verifying corpus", NULL,
				 NULL);
	source = standard_store_verify_corpus(store, standard_id, revision, false);

	if (!source)
		return NULL;

	/*
	 * Page furniture and contents entries stay in the canonical corpus for
	 * provenance, but they are navigation, not normative text to retrieve.
	 */

	all = standard_store_load_units(store, standard_id, revision);

	if (!all)
		return NULL;

	units = sp_vec_new();

	for (i = 0; i < all->len; i++) {
		struct standard_document_unit *unit = static_cast<struct standard_document_unit*>(all->items[i]);

		if (unit->retrievable)
			sp_vec_push(units, unit);
	}

	if (!units->len)
		return static_cast<struct standard_index_manifest*>(sp_raise(&StandardStoreError, "canonical corpus has no retrievable units"));

	documents = spv_dict();
	document_frequency = spv_dict();

	for (i = 0; i < units->len; i++) {
		struct standard_document_unit *unit = static_cast<struct standard_document_unit*>(units->items[i]);
		struct sp_strv *parts = sp_strv_new(), *tokens;
		sp_val *frequencies = spv_dict();
		struct sp_strv *terms;

		standard_progress_report(opts->progress, opts->progress_ctx, "lexical index",
					 spv_int((int64_t)i + 1), spv_int((int64_t)units->len));

		/*
		 * The same structural context the vector side indexes, so one
		 * representation is searched both ways. Empty for a unit whose
		 * store recorded no grid.
		 */

		sp_strv_push(parts, sp_or(unit->section, ""));
		sp_strv_extend(parts, unit->heading_path);
		sp_strv_extend(parts, standard_vector_index_structural_context(unit));
		sp_strv_push(parts, unit->text);
		tokens = standard_retrieval_tokenize(sp_join(" ", parts));

		for (j = 0; j < tokens->len; j++)
			spv_set_int(frequencies, tokens->items[j],
				    spv_get_int(frequencies, tokens->items[j], 0) + 1);

		spv_set(documents, unit->source_id,
			spv_dict_of("length", spv_int((int64_t)tokens->len),
				    "terms", sorted_dict(frequencies), NULL));
		total_length += (int64_t)tokens->len;
		terms = spv_keys(frequencies);

		for (j = 0; j < terms->len; j++)
			spv_set_int(document_frequency, terms->items[j],
				    spv_get_int(document_frequency, terms->items[j], 0) + 1);
	}

	sorted_frequency = sorted_dict(document_frequency);
	index = spv_dict_of(
		"schema_version", spv_int(1),
		"standard_id", spv_str(standard_id),
		"revision", spv_str(revision),
		"document_count", spv_int((int64_t)units->len),
		"average_document_length", spv_float((double)total_length / (double)units->len),
		"documents", sorted_dict(documents),
		"document_frequency", sorted_frequency,
		"tokenizer_config", standard_retrieval_tokenizer_config(),
		"bm25", spv_dict_of("k1", spv_float(1.5), "b", spv_float(0.75), NULL),
		NULL);
	config_fingerprint = standard_schema_sha256_json(standard_retrieval_tokenizer_config());

	if (!config_fingerprint)
		return NULL;

	fingerprint = standard_schema_sha256_json(spv_dict_of(
		"indexer_version", spv_str(indexer_version),
		"source_corpus_sha256", spv_str(source->corpus_manifest_sha256),
		"index", index, NULL));

	if (!fingerprint)
		return NULL;

	created_at = !sp_empty(opts->created_at) ? opts->created_at
						 : sp_datetime_now_iso(true, "seconds");
	manifest = standard_index_manifest_new();
	manifest->standard_id = standard_id;
	manifest->revision = revision;
	manifest->source_pdf_sha256 = source->source_pdf_sha256;
	manifest->source_corpus_sha256 = source->corpus_manifest_sha256;
	manifest->index_type = "bm25";
	manifest->index_version = 1;
	manifest->indexer_version = indexer_version;
	manifest->tokenizer_config_fingerprint = config_fingerprint;
	manifest->index_fingerprint = fingerprint;
	manifest->created_at = created_at;

	if (standard_index_manifest_post_init(manifest) < 0)
		return NULL;

	if (standard_store_save_index(store, manifest, index) < 0)
		return NULL;

	return manifest;
}

/**
 * @brief Creates an empty search result.
 *
 * @return A zeroed result with an empty heading path and the match reason
 *         "lexical".
 */

struct standard_search_result *standard_search_result_new(void)
{
	struct standard_search_result *self = SP_NEW(struct standard_search_result);

	self->heading_path = sp_strv_new();
	self->match_reason = "lexical";

	return self;
}

/**
 * @brief Gives a string value, or None for NULL.
 *
 * @param s  Text, or NULL.
 * @return The value; NULL for None.
 */

static sp_val *str_or_none(const char *s)
{
	return s ? spv_str(s) : NULL;
}

/**
 * @brief Serializes a search result.
 *
 * @param self  Search result.
 * @return A dict with one key per field, in the order a tool reports them.
 */

sp_val *standard_search_result_to_val(const struct standard_search_result *self)
{
	sp_val *d = spv_dict();

	spv_set(d, "source_id", spv_str(self->source_id));
	spv_set(d, "standard_id", spv_str(self->standard_id));
	spv_set(d, "revision", spv_str(self->revision));
	spv_set(d, "section", str_or_none(self->section));
	spv_set(d, "page", spv_int(self->page));
	spv_set(d, "heading_path", spv_from_strv(self->heading_path));
	spv_set(d, "content_type", spv_str(self->content_type));
	spv_set(d, "modality", spv_str(self->modality));
	spv_set(d, "snippet", spv_str(self->snippet));
	spv_set(d, "score", spv_float(self->score));
	spv_set(d, "lexical_score", self->lexical_score);
	spv_set(d, "vector_score", self->vector_score);
	spv_set(d, "rank", spv_int(self->rank));
	spv_set(d, "lexical_rank", self->lexical_rank);
	spv_set(d, "vector_rank", self->vector_rank);
	spv_set(d, "fused_rank", self->fused_rank);
	spv_set(d, "match_reason", spv_str(self->match_reason));
	spv_set(d, "exact_section_match", spv_bool(self->exact_section_match));
	spv_set(d, "exact_term_match", spv_bool(self->exact_term_match));
	spv_set(d, "parent_source_id", str_or_none(self->parent_source_id));
	spv_set(d, "referenced_from", str_or_none(self->referenced_from));
	spv_set(d, "cross_reference_relation", str_or_none(self->cross_reference_relation));

	return d;
}

/**
 * @brief Creates an empty search response.
 *
 * @return A zeroed response with no results, no expanded references, an empty
 *         capability and STANDARD_RETRIEVAL_NO_COMPLETION.
 */

struct standard_search_response *standard_search_response_new(void)
{
	struct standard_search_response *self = SP_NEW(struct standard_search_response);

	self->results = sp_vec_new();
	self->expanded_cross_reference_ids = sp_strv_new();
	self->retrieval_capability = "";
	self->evidence_completion = STANDARD_RETRIEVAL_NO_COMPLETION;

	return self;
}

/**
 * @brief Names what a run had: both rankings, one by choice, or one by absence.
 *
 * @param requested  Mode asked for.
 * @param used       Mode actually used.
 * @return One of the capability names.
 */

static const char *capability(const char *requested, const char *used)
{
	if (sp_streq(used, "lexical_fallback"))
		return STANDARD_RETRIEVAL_HYBRID_DEGRADED_NO_VECTOR;

	if (sp_streq(used, "lexical"))
		return STANDARD_RETRIEVAL_LEXICAL_ONLY;

	if (sp_streq(used, "vector"))
		return STANDARD_RETRIEVAL_VECTOR_ONLY;

	return STANDARD_RETRIEVAL_HYBRID_LEXICAL_VECTOR;
}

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
						  struct standard_retrieval_policy *policy)
{
	struct standard_retrieval *self = SP_NEW(struct standard_retrieval);

	self->store = store;
	self->embedder = embedder;
	self->policy = policy ? policy : standard_retrieval_policy_new();
	self->last_response = NULL;
	self->last_expansion = spv_dict();
	self->completion = NULL;

	return self;
}

/**
 * @brief Ranks the units of a revision by BM25 against a query.
 *
 * @param self         Retrieval.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @param query        The query.
 * @param section      Only this section; NULL for any.
 * @return Vector of struct scored *, best first, at most the policy's lexical
 *         candidate count; NULL with a pending error on failure.
 * @exception StandardStoreError, FileNotFoundError when the index is unavailable.
 */

static struct sp_vec *lexical(struct standard_retrieval *self, const char *standard_id,
			      const char *revision, const char *query, const char *section)
{
	sp_val *index, *document_frequency, *documents, *bm25;
	struct sp_vec *all, *scored;
	struct sp_map *units;
	struct sp_strv *terms;
	const char *exact_section;
	int64_t count;
	double avg, k1, b;
	const char *source_id;
	sp_val *document;
	size_t j;

	if (standard_store_load_index(self->store, standard_id, revision, false, NULL, &index) < 0)
		return NULL;

	all = standard_store_load_units(self->store, standard_id, revision);

	if (!all)
		return NULL;

	units = units_by_id(all);
	count = spv_as_int(spv_get(index, "document_count"), 0);
	avg = spv_as_float(spv_get(index, "average_document_length"), 0);

	if (!avg)
		avg = 1;

	/*
	 * A question asks with the stem; the document defines the family. The
	 * terms added here are the bound standard's own, and nothing is
	 * removed.
	 */

	document_frequency = spv_get(index, "document_frequency");
	terms = standard_query_expansion_expand(standard_retrieval_tokenize(query),
						document_frequency, document_frequency, count,
						query, &self->last_expansion);
	bm25 = spv_get(index, "bm25");
	k1 = spv_as_float(spv_get(bm25, "k1"), 0);
	b = spv_as_float(spv_get(bm25, "b"), 0);
	exact_section = exact_section_of(query);
	scored = sp_vec_new();
	documents = spv_get(index, "documents");
	source_id = NULL;
	document = NULL;

	SPV_DICT_FOREACH(documents, source_id, document) {
		struct standard_document_unit *unit = unit_at(units, source_id);
		sp_val *document_terms = spv_get(document, "terms");
		int64_t length = spv_as_int(spv_get(document, "length"), 0);
		double score = 0.0;

		if (!unit)
			return NULL;

		if (section && !same_section(unit->section, section))
			continue;

		/*
		 * A term contributes in proportion to how often it appears here
		 * and how rare it is across the corpus, damped by k1 and
		 * normalised for document length by b.
		 */

		for (j = 0; j < terms->len; j++) {
			int64_t frequency = spv_as_int(spv_get(document_terms, terms->items[j]), 0);
			int64_t frequency_docs;
			double inverse, norm;

			if (!frequency)
				continue;

			frequency_docs = spv_as_int(spv_get(document_frequency, terms->items[j]), 0);
			inverse = log(1 + ((double)(count - frequency_docs) + .5) /
					      ((double)frequency_docs + .5));
			norm = (double)frequency + k1 * (1 - b + b * (double)length / avg);
			score += inverse * (double)frequency * (k1 + 1) / norm;
		}

		/* A query that names a section is asking for that section. */

		if (exact_section && sp_streq(exact_section, unit->section))
			score += 1000;

		if (score > 0)
			sp_vec_push(scored, scored_new(score, source_id));
	}

	sp_vec_sort(scored, cmp_scored, NULL);

	return sp_vec_slice(scored, 0, self->policy->lexical_candidate_count);
}

/**
 * @brief Ranks the units of a revision by vector similarity to a query.
 *
 * Vectors are only comparable within one model at one revision, so a
 * mismatch is refused rather than searched against.
 *
 * @param self         Retrieval.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @param query        The query.
 * @param section      Only this section; NULL for any.
 * @return Vector of struct scored *, best first, at most the policy's vector
 *         candidate count; NULL with a pending error on failure.
 * @exception StandardStoreError when no embedder is configured, the model or
 *            the dimension does not match the index, or the index is unusable.
 * @exception FileNotFoundError when the revision has no vector index.
 */

static struct sp_vec *vector(struct standard_retrieval *self, const char *standard_id,
			     const char *revision, const char *query, const char *section)
{
	struct standard_vector_index_manifest *manifest;
	const struct vector_matrix *matrix;
	struct sp_vec *scored;
	sp_val *index, *ids;
	double *query_vector;
	float *query32;
	size_t dimension = 0, n, i, d;
	struct sp_map *units = NULL;

	if (!self->embedder)
		return static_cast<struct sp_vec*>(sp_raise(&StandardStoreError, "no local standard embedder is configured"));

	if (standard_store_load_vector_index(self->store, standard_id, revision, false, &manifest,
					     &index) < 0)
		return NULL;

	if (!sp_streq(manifest->embedding_model_id, self->embedder->model_id) ||
	    !sp_streq(manifest->embedding_model_revision, self->embedder->model_revision))
		return static_cast<struct sp_vec*>(sp_raise(&StandardStoreError,
				"configured embedding model does not match vector index"));

	query_vector = self->embedder->embed_query(self->embedder->self, query, &dimension);

	if (!query_vector)
		return NULL;

	if ((int64_t)dimension != manifest->embedding_dimension)
		return static_cast<struct sp_vec*>(sp_raise(&StandardStoreError, "vector dimension mismatch"));

	ids = spv_get(index, "ids");
	matrix = static_cast<const struct vector_matrix*>(spv_as_ptr(spv_get(index, "matrix")));
	n = spv_len(ids);

	query32 = static_cast<float*>(sp_alloc_atomic(sizeof(float) * (dimension ? dimension : 1)));

	for (d = 0; d < dimension; d++)
		query32[d] = (float)query_vector[d];

	if (section) {
		struct sp_vec *all = standard_store_load_units(self->store, standard_id, revision);

		if (!all)
			return NULL;

		units = units_by_id(all);
	}

	scored = sp_vec_new();

	for (i = 0; i < n; i++) {
		const char *source_id = spv_as_str(spv_at(ids, (int64_t)i));
		const float *row = vector_matrix_row(matrix, i);
		float score = 0.0f;

		if (units) {
			struct standard_document_unit *unit = unit_at(units, source_id);

			if (!unit)
				return NULL;

			if (!same_section(unit->section, section))
				continue;
		}

		for (d = 0; d < dimension; d++)
			score += row[d] * query32[d];

		sp_vec_push(scored, scored_new((double)score, source_id));
	}

	/* A full sort breaks a tie at the cut by source id. */

	sp_vec_sort(scored, cmp_scored, NULL);

	return sp_vec_slice(scored, 0, self->policy->vector_candidate_count);
}

/**
 * @brief Tells whether the pending error is one the vector side may fail with.
 *
 * @return true for FileNotFoundError, StandardStoreError and RuntimeError.
 */

static bool vector_unavailable(void)
{
	return sp_err_is(&FileNotFoundError) || sp_err_is(&StandardStoreError) ||
	       sp_err_is(&RuntimeError);
}

/**
 * @brief Maps each candidate of a ranking to its rank, from 1.
 *
 * @param ranking  Vector of struct scored *.
 * @return Source id to the rank, stored as an integer in the pointer.
 */

static struct sp_map *ranks_of(const struct sp_vec *ranking)
{
	struct sp_map *ranks = sp_map_new();
	size_t i;

	for (i = 0; i < ranking->len; i++) {
		const struct scored *item = static_cast<const struct scored*>(ranking->items[i]);

		sp_map_set(ranks, item->source_id, (void *)(uintptr_t)(i + 1));
	}

	return ranks;
}

/**
 * @brief Maps each candidate of a ranking to its score.
 *
 * @param ranking  Vector of struct scored *.
 * @return Source id to the struct scored * holding its score.
 */

static struct sp_map *scores_of(const struct sp_vec *ranking)
{
	struct sp_map *scores = sp_map_new();
	size_t i;

	for (i = 0; i < ranking->len; i++) {
		struct scored *item = static_cast<struct scored*>(ranking->items[i]);

		sp_map_set(scores, item->source_id, item);
	}

	return scores;
}

/** @brief What the final ordering of the primary hits needs to know. */

struct order_ctx {
	struct sp_map *units;      /**< Source id to struct standard_document_unit *. */
	const char *exact_section; /**< Section the query names, or NULL. */
};

/**
 * @brief Tells whether a candidate lies in the section the query names.
 *
 * @param ctx        Ordering context.
 * @param source_id  Candidate.
 * @return 1 when it does, else 0.
 */

static int in_exact_section(const struct order_ctx *ctx, const char *source_id)
{
	const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(sp_map_get(ctx->units, source_id));

	return ctx->exact_section && unit && sp_streq(unit->section, ctx->exact_section);
}

/**
 * @brief Orders the primary hits: the named section first, then by score, then by id.
 *
 * @param a    First candidate.
 * @param b    Second candidate.
 * @param ctx  struct order_ctx *.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_ordered(const void *a, const void *b, void *ctx)
{
	const struct scored *x = static_cast<const struct scored*>(a), *y = static_cast<const struct scored*>(b);
	int ex = in_exact_section(static_cast<const struct order_ctx*>(ctx), x->source_id);
	int ey = in_exact_section(static_cast<const struct order_ctx*>(ctx), y->source_id);

	if (ex != ey)
		return ex > ey ? -1 : 1;

	return cmp_scored(a, b, NULL);
}

/**
 * @brief Appends the resolved cross references of the primary hits.
 *
 * A clause that refers to another is incomplete without it, so a bounded
 * number of resolved references are pulled in alongside.
 *
 * @param self         Retrieval.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @param primary      Vector of struct scored *, the primary hits.
 * @param expanded     Receives struct appended *, in the order reached.
 * @return 0, or -1 with a pending error.
 */

static int expand_cross_references(struct standard_retrieval *self, const char *standard_id,
				   const char *revision, const struct sp_vec *primary,
				   struct sp_vec *expanded)
{
	int64_t limit = self->policy->cross_reference_expansion_limit;
	struct sp_set *selected = sp_set_new();
	sp_val *crossrefs, *entries;
	size_t i;

	if (standard_store_load_cross_reference_index(self->store, standard_id, revision, false,
						      NULL, &crossrefs) < 0) {
		if (sp_err_is(&FileNotFoundError) || sp_err_is(&StandardStoreError)) {
			sp_err_clear();
			return 0;
		}

		return -1;
	}

	if (!spv_has(crossrefs, "entries"))
		return SP_RAISE_INT(&KeyError, "'entries'");

	entries = spv_get(crossrefs, "entries");

	for (i = 0; i < primary->len; i++)
		sp_set_add(selected, ((const struct scored *)primary->items[i])->source_id);

	for (i = 0; i < primary->len; i++) {
		const char *source_id = ((const struct scored *)primary->items[i])->source_id;
		sp_val *relations = spv_get(entries, source_id), *relation;

		SPV_LIST_FOREACH(relations, relation) {
			if (sp_streq(spv_as_str(spv_get(relation, "status")), "resolved")) {
				sp_val *targets = spv_get(relation, "target_source_ids"), *target;

				SPV_LIST_FOREACH(targets, target) {
					const char *target_id = spv_as_str(target);
					struct appended *item;

					if (sp_set_has(selected, target_id))
						continue;

					item = SP_NEW(struct appended);
					item->score = 0.0;
					item->source_id = target_id;
					item->referenced_from = source_id;
					sp_vec_push(expanded, item);
					sp_set_add(selected, target_id);

					if ((int64_t)expanded->len >= limit)
						break;
				}
			}

			if ((int64_t)expanded->len >= limit)
				break;
		}

		if ((int64_t)expanded->len >= limit)
			break;
	}

	return 0;
}

/**
 * @brief Tells how many companions an operator has asked for. Zero means off.
 *
 * SPEAR_STANDARD_EVIDENCE_COMPLETION wins when set, for one session;
 * otherwise the document's own setting, since that is what was measured.
 *
 * @param self         Retrieval.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @return The budget; -1 never: a failure to read the settings counts as off,
 *         but any other error is left pending (test sp_err()).
 */

static int64_t completion_budget(struct standard_retrieval *self, const char *standard_id,
				 const char *revision)
{
	const char *configured = sp_strip(sp_env_get("SPEAR_STANDARD_EVIDENCE_COMPLETION", ""));
	sp_val *declared;
	int64_t value;

	if (*configured) {
		if (!sp_parse_int(configured, &value))
			return 0;

		return value > 0 ? value : 0;
	}

	declared = standard_store_load_retrieval_settings(self->store, standard_id, revision);

	if (!declared) {
		if (sp_err_is(&StandardStoreError))
			sp_err_clear();

		return 0;
	}

	return spv_as_int(spv_get(declared, "evidence_completion"), 0);
}

/**
 * @brief Gives the atoms reached from the primary hits along a document relation.
 *
 * Built from the corpus alone. The benchmark is not readable from here and
 * must never be: a retriever that could see its own gold could be tuned to
 * the questions it is meant to answer blind.
 *
 * @param self      Retrieval.
 * @param query     The query.
 * @param primary   Source ids of the primary hits.
 * @param expanded  Vector of struct appended *, the cross references taken.
 * @param units     Vector of struct standard_document_unit *, the corpus.
 * @param budget    Most companions to take.
 * @param key       Standard and revision the corpus belongs to.
 * @return A list of companion dicts, as completion_candidates() gives them;
 *         NULL with a pending error on failure.
 */

static sp_val *companions(struct standard_retrieval *self, const char *query,
			  const struct sp_strv *primary, const struct sp_vec *expanded,
			  const struct sp_vec *units, int64_t budget, const char *key)
{
	struct sp_set *already;
	sp_val *found;
	size_t i;

	if (!budget || !primary->len)
		return spv_list();

	/* One retrieval may search several standards: never reuse another's corpus. */

	if (!self->completion || !sp_streq(self->completion_key, key)) {
		sp_val *dicts = spv_list();

		for (i = 0; i < units->len; i++)
			spv_append(dicts, standard_document_unit_to_val(static_cast<const struct standard_document_unit*>(units->items[i])));

		self->completion = completion_new(dicts);

		if (!self->completion)
			return NULL;

		self->completion_key = sp_strdup(key);
	}

	already = sp_set_from_strv(primary);

	for (i = 0; i < expanded->len; i++)
		sp_set_add(already, ((const struct appended *)expanded->items[i])->source_id);

	found = completion_candidates(self->completion, query, sp_set_items(already));

	if (!found)
		return NULL;

	return spv_slice(found, 0, budget);
}

/**
 * @brief Writes what a hit shows of its unit.
 *
 * A cut snippet that ends in an ellipsis reads as a finished clause with a
 * trailing pause, so a cut says what was cut and what to call to read the
 * rest.
 *
 * @param text  Text of the unit.
 * @return The text, whole or cut with a notice.
 */

static char *snippet_of(const char *text)
{
	size_t length = sp_cplen(text);

	if (length <= SNIPPET_CHARS)
		return sp_strdup(text);

	return sp_fmt("%s [\xe2\x80\xa6TRUNCATED at %d of %zu characters. This is NOT the complete "
		      "clause and may stop mid-sentence; call standard.fetch on this source_id "
		      "to read it in full.]",
		      sp_rstrip(sp_cpslice(text, 0, SNIPPET_CHARS)), SNIPPET_CHARS, length);
}

/**
 * @brief Gives the identifier a response is fingerprinted with.
 *
 * @param binding  Binding of the revision.
 * @return Its retrieval fingerprint, or its index fingerprint when that is absent.
 */

static const char *fingerprint_of(const struct standard_binding *binding)
{
	return !sp_empty(binding->retrieval_fingerprint) ? binding->retrieval_fingerprint
							 : binding->index_fingerprint;
}

/**
 * @brief Answers a query that is exactly a source identifier.
 *
 * @param self         Retrieval.
 * @param standard_id  Identifier of the standard.
 * @param revision     Revision of the standard.
 * @param source_id    The identifier.
 * @param section      Only this section; NULL for any.
 * @param mode         Mode asked for.
 * @param binding      Binding of the revision.
 * @return The response; NULL with a pending error on failure.
 */

static struct standard_search_response *
exact_source(struct standard_retrieval *self, const char *standard_id, const char *revision,
	     const char *source_id, const char *section, const char *mode,
	     const struct standard_binding *binding)
{
	struct standard_document_unit *unit;
	struct standard_search_response *response;

	unit = standard_store_resolve_source(self->store, standard_id, revision, source_id);

	if (!unit)
		return NULL;

	response = standard_search_response_new();

	if (!(section && !same_section(unit->section, section))) {
		struct standard_search_result *result = standard_search_result_new();

		result->source_id = unit->source_id;
		result->standard_id = unit->standard_id;
		result->revision = unit->revision;
		result->section = unit->section;
		result->page = unit->page;
		result->heading_path = unit->heading_path;
		result->content_type = standard_content_type_str(unit->content_type);
		result->modality = standard_modality_str(unit->modality);
		result->snippet = sp_cpslice(unit->text, 0, 500);
		result->score = 2000.0;
		result->rank = 1;
		result->parent_source_id = unit->parent_source_id;
		result->lexical_rank = spv_int(1);
		result->match_reason = "exact_source";
		result->exact_section_match = false;
		result->exact_term_match = true;
		sp_vec_push(response->results, result);
	}

	response->retrieval_mode_requested = mode;
	response->retrieval_mode_used = "exact_source";
	response->lexical_candidate_count = (int64_t)response->results->len;
	response->vector_candidate_count = 0;
	response->retrieval_fingerprint = fingerprint_of(binding);
	response->retrieval_capability = STANDARD_RETRIEVAL_EXACT_SOURCE;
	self->last_response = response;

	return response;
}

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
				   const struct standard_retrieval_search_opts *opts)
{
	struct standard_retrieval_search_opts defaults = { 0 };
	struct standard_search_response *response;
	struct standard_binding *binding;
	struct sp_vec *lexical_hits, *vector_hits, *ordered, *primary, *expanded, *all, *hits;
	struct sp_map *lr, *vr, *ls, *vs, *units, *relations;
	struct sp_strv *primary_ids;
	struct sp_set *query_terms;
	struct order_ctx order;
	const char *mode, *used, *section, *stripped, *exact_section;
	bool expand;
	int64_t limit, budget;
	sp_val *found, *item;
	size_t i;

	if (!opts)
		opts = &defaults;

	section = opts->section;
	mode = opts->mode ? opts->mode : "hybrid";
	expand = opts->expand_cross_references ? spv_truthy(opts->expand_cross_references) : true;
	stripped = sp_strip(sp_or(query, ""));

	if (!*stripped)
		return static_cast<struct standard_search_response*>(sp_raise(&ValueError, "standard search query must not be empty"));

	limit = opts->limit ? spv_as_int(opts->limit, 0) : self->policy->final_top_k;

	if (!(1 <= limit && limit <= 20) ||
	    !(sp_streq(mode, "lexical") || sp_streq(mode, "vector") || sp_streq(mode, "hybrid")))
		return static_cast<struct standard_search_response*>(sp_raise(&ValueError, "invalid standard retrieval limit or mode"));

	binding = standard_store_binding(self->store, standard_id, revision, NULL);

	if (!binding)
		return NULL;

	/* A bare source id is a direct lookup, not a search. */

	if (sp_re_fullmatch(source_query(), stripped))
		return exact_source(self, standard_id, revision, stripped, section, mode, binding);

	if (!sp_streq(mode, "vector")) {
		lexical_hits = lexical(self, standard_id, revision, query, section);

		if (!lexical_hits)
			return NULL;
	} else {
		lexical_hits = sp_vec_new();
	}

	vector_hits = sp_vec_new();
	used = mode;

	/*
	 * Vector search is optional infrastructure; without it retrieval falls
	 * back to lexical and says so, rather than silently returning less.
	 */

	if (!sp_streq(mode, "lexical")) {
		struct sp_vec *got = vector(self, standard_id, revision, query, section);

		if (got) {
			vector_hits = got;
		} else if (vector_unavailable()) {
			sp_err_clear();
			used = "lexical_fallback";

			if (sp_streq(mode, "vector")) {
				lexical_hits = lexical(self, standard_id, revision, query, section);

				if (!lexical_hits)
					return NULL;
			}
		} else {
			return NULL;
		}
	}

	lr = ranks_of(lexical_hits);
	vr = ranks_of(vector_hits);
	ls = scores_of(lexical_hits);
	vs = scores_of(vector_hits);

	/*
	 * Hybrid mode fuses the two rankings by reciprocal rank: a result ranked
	 * well by either is kept without making two incomparable scores
	 * comparable.
	 */

	if (sp_streq(used, "lexical") || sp_streq(used, "lexical_fallback")) {
		ordered = sp_vec_copy(lexical_hits);
	} else if (sp_streq(used, "vector")) {
		ordered = sp_vec_copy(vector_hits);
	} else {
		struct sp_set *ids = sp_set_new();
		struct sp_strv *members;

		for (i = 0; i < lexical_hits->len; i++)
			sp_set_add(ids, ((const struct scored *)lexical_hits->items[i])->source_id);

		for (i = 0; i < vector_hits->len; i++)
			sp_set_add(ids, ((const struct scored *)vector_hits->items[i])->source_id);

		members = sp_set_items(ids);
		ordered = sp_vec_new();

		for (i = 0; i < members->len; i++) {
			const char *sid = members->items[i];
			double fused = 0;

			if (sp_map_has(lr, sid))
				fused += 1.0 / (double)(self->policy->rrf_constant +
							(int64_t)(uintptr_t)sp_map_get(lr, sid));

			if (sp_map_has(vr, sid))
				fused += 1.0 / (double)(self->policy->rrf_constant +
							(int64_t)(uintptr_t)sp_map_get(vr, sid));

			sp_vec_push(ordered, scored_new(fused, sid));
		}
	}

	all = standard_store_load_units(self->store, standard_id, revision);

	if (!all)
		return NULL;

	units = units_by_id(all);
	exact_section = exact_section_of(query);

	for (i = 0; i < ordered->len; i++) {
		if (!unit_at(units, ((const struct scored *)ordered->items[i])->source_id))
			return NULL;
	}

	order.units = units;
	order.exact_section = exact_section;
	sp_vec_sort(ordered, cmp_ordered, &order);
	primary = sp_vec_slice(ordered, 0, limit);
	expanded = sp_vec_new();

	if (expand && primary->len) {
		if (expand_cross_references(self, standard_id, revision, primary, expanded) < 0)
			return NULL;
	}

	/*
	 * Evidence a primary hit is incomplete without, appended after it and
	 * never in front of it. Off unless an operator asks for it.
	 */

	budget = completion_budget(self, standard_id, revision);

	if (sp_err())
		return NULL;

	primary_ids = sp_strv_new();

	for (i = 0; i < primary->len; i++)
		sp_strv_push(primary_ids, ((const struct scored *)primary->items[i])->source_id);

	found = companions(self, query, primary_ids, expanded, all, budget,
			   sp_cat(standard_id, "\n", revision, NULL));

	if (!found)
		return NULL;

	query_terms = sp_set_from_strv(standard_retrieval_tokenize(query));
	relations = sp_map_new();

	SPV_LIST_FOREACH(found, item)
		sp_map_set(relations, spv_get_str(item, "source_id"), item);

	hits = sp_vec_new();

	for (i = 0; i < primary->len; i++) {
		const struct scored *item = static_cast<const struct scored*>(primary->items[i]);
		struct appended *hit = SP_NEW(struct appended);

		hit->score = item->score;
		hit->source_id = item->source_id;
		sp_vec_push(hits, hit);
	}

	sp_vec_extend(hits, expanded);

	SPV_LIST_FOREACH(found, item) {
		struct appended *hit = SP_NEW(struct appended);

		hit->score = 0.0;
		hit->source_id = spv_get_str(item, "source_id");
		hit->referenced_from = spv_get_str(item, "reached_from");
		sp_vec_push(hits, hit);
	}

	response = standard_search_response_new();

	for (i = 0; i < hits->len; i++) {
		const struct appended *hit = static_cast<const struct appended*>(hits->items[i]);
		int64_t rank = (int64_t)i + 1;
		struct standard_document_unit *unit = unit_at(units, hit->source_id);
		struct standard_search_result *result;
		sp_val *companion;
		bool exact, exact_term;

		if (!unit)
			return NULL;

		exact = exact_section && sp_streq(unit->section, exact_section);
		exact_term = sp_set_len(query_terms) &&
			     sp_set_issubset(query_terms,
					     sp_set_from_strv(standard_retrieval_tokenize(unit->text)));
		companion = static_cast<sp_val*>(sp_map_get(relations, hit->source_id));
		result = standard_search_result_new();
		result->source_id = unit->source_id;
		result->standard_id = unit->standard_id;
		result->revision = unit->revision;
		result->section = unit->section;
		result->page = unit->page;
		result->heading_path = unit->heading_path;
		result->content_type = standard_content_type_str(unit->content_type);
		result->modality = standard_modality_str(unit->modality);
		result->snippet = snippet_of(unit->text);
		result->score = round_to(hit->score, 8);
		result->rank = rank;
		result->parent_source_id = unit->parent_source_id;

		if (sp_map_has(lr, hit->source_id))
			result->lexical_rank = spv_int((int64_t)(uintptr_t)sp_map_get(lr, hit->source_id));

		if (sp_map_has(vr, hit->source_id))
			result->vector_rank = spv_int((int64_t)(uintptr_t)sp_map_get(vr, hit->source_id));

		if (sp_streq(used, "hybrid") && !hit->referenced_from)
			result->fused_rank = spv_int(rank);

		if (companion)
			result->match_reason = spv_get_str(companion, "relation");
		else if (hit->referenced_from)
			result->match_reason = "cross_reference";
		else if (exact)
			result->match_reason = "exact_section";
		else if (sp_map_has(lr, hit->source_id) && sp_map_has(vr, hit->source_id))
			result->match_reason = "hybrid";
		else if (sp_map_has(vr, hit->source_id))
			result->match_reason = "vector";
		else
			result->match_reason = "lexical";

		result->exact_section_match = exact;
		result->exact_term_match = exact_term;
		result->referenced_from = hit->referenced_from;
		result->cross_reference_relation = hit->referenced_from ? "direct_one_hop" : NULL;

		if (sp_map_has(ls, hit->source_id))
			result->lexical_score = spv_float(round_to(
				((const struct scored *)sp_map_get(ls, hit->source_id))->score, 8));

		if (sp_map_has(vs, hit->source_id))
			result->vector_score = spv_float(round_to(
				((const struct scored *)sp_map_get(vs, hit->source_id))->score, 8));

		sp_vec_push(response->results, result);
	}

	response->retrieval_mode_requested = mode;
	response->retrieval_mode_used = used;
	response->lexical_candidate_count = (int64_t)lexical_hits->len;
	response->vector_candidate_count = (int64_t)vector_hits->len;

	for (i = 0; i < expanded->len; i++)
		sp_strv_push(response->expanded_cross_reference_ids,
			     ((const struct appended *)expanded->items[i])->source_id);

	response->retrieval_fingerprint = fingerprint_of(binding);
	response->retrieval_capability = capability(mode, used);
	response->evidence_completion = (spv_len(found) || budget)
						? STANDARD_RETRIEVAL_STRUCTURAL_COMPLETION
						: STANDARD_RETRIEVAL_NO_COMPLETION;
	response->completion_budget = budget;
	self->last_response = response;

	return response;
}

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
					 const struct standard_retrieval_search_opts *opts)
{
	struct standard_search_response *response =
		standard_retrieval_search_response(self, standard_id, revision, query, opts);

	return response ? response->results : NULL;
}

/**
 * @brief Gives one unit, carrying the citation it would be cited by.
 *
 * Every field a citation needs is already on the unit, so the rendered string
 * alone is added: repeating the fields would grow every fetch payload for
 * nothing. A unit whose identity will not make a citation is returned without
 * one rather than failing the fetch: the text is still evidence.
 *
 * @param unit  The unit.
 * @return Its dict, with "citation_rendered" when a citation could be made.
 */

static sp_val *with_citation(const struct standard_document_unit *unit)
{
	sp_val *payload = standard_document_unit_to_val(unit);
	struct standard_citation *citation = standard_citation_new();
	char *rendered;

	citation->standard_id = unit->standard_id;
	citation->revision = unit->revision;
	citation->section = unit->section;
	citation->page = unit->page;
	citation->source_id = unit->source_id;

	if (standard_citation_post_init(citation) < 0 ||
	    !(rendered = standard_citation_render(citation))) {
		if (sp_err_is(&StandardSchemaError) || sp_err_is(&TypeError) ||
		    sp_err_is(&ValueError))
			sp_err_clear();

		return payload;
	}

	spv_set_str(payload, "citation_rendered", rendered);

	return payload;
}

/**
 * @brief Orders units by page, then section, then source identifier.
 *
 * @param a    First unit.
 * @param b    Second unit.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_reading_order(const void *a, const void *b, void *ctx)
{
	const struct standard_document_unit *x = static_cast<const struct standard_document_unit*>(a), *y = static_cast<const struct standard_document_unit*>(b);
	int c;

	if (x->page != y->page)
		return x->page < y->page ? -1 : 1;

	c = strcmp(sp_or(x->section, ""), sp_or(y->section, ""));

	if (c)
		return c;

	return strcmp(x->source_id, y->source_id);
}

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
				 bool include_parent, int64_t neighbor_limit)
{
	struct standard_document_unit *unit, *parent_unit = NULL;
	struct standard_citation *citation;
	struct sp_vec *ordered, *window;
	sp_val *parent = NULL, *neighbors, *resolved, *unresolved, *crossrefs;
	int64_t position = -1;
	size_t i;

	unit = standard_store_resolve_source(self->store, standard_id, revision, source_id);

	if (!unit)
		return NULL;

	if (include_parent && !sp_empty(unit->parent_source_id)) {
		parent_unit = standard_store_resolve_source(self->store, standard_id, revision,
							    unit->parent_source_id);

		if (!parent_unit)
			return NULL;
	}

	if (parent_unit)
		parent = with_citation(parent_unit);

	ordered = standard_store_load_units(self->store, standard_id, revision);

	if (!ordered)
		return NULL;

	ordered = sp_vec_copy(ordered);
	sp_vec_sort(ordered, cmp_reading_order, NULL);

	for (i = 0; i < ordered->len; i++) {
		if (sp_streq(((const struct standard_document_unit *)ordered->items[i])->source_id,
			     source_id)) {
			position = (int64_t)i;
			break;
		}
	}

	if (position < 0)
		return static_cast<sp_val*>(sp_raise(&StopIteration, "%s", ""));

	window = sp_vec_slice(ordered, position - neighbor_limit > 0 ? position - neighbor_limit : 0,
			      position);
	sp_vec_extend(window, sp_vec_slice(ordered, position + 1, position + 1 + neighbor_limit));
	neighbors = spv_list();

	for (i = 0; i < window->len; i++) {
		const struct standard_document_unit *item = static_cast<const struct standard_document_unit*>(window->items[i]);

		if (same_section(item->section, unit->section))
			spv_append(neighbors, with_citation(item));
	}

	resolved = spv_list();
	unresolved = spv_list();

	if (standard_store_load_cross_reference_index(self->store, standard_id, revision, false,
						      NULL, &crossrefs) < 0) {
		if (!(sp_err_is(&FileNotFoundError) || sp_err_is(&StandardStoreError)))
			return NULL;

		sp_err_clear();
		unresolved = spv_list();

		for (i = 0; i < unit->cross_references->len; i++)
			spv_append(unresolved,
				   spv_dict_of("literal", spv_str(unit->cross_references->items[i]),
					       "status", spv_str("unresolved"), NULL));
	} else {
		sp_val *entries, *relation;

		if (!spv_has(crossrefs, "entries"))
			return static_cast<sp_val*>(sp_raise(&KeyError, "'entries'"));

		entries = spv_get(crossrefs, "entries");

		SPV_LIST_FOREACH(spv_get(entries, source_id), relation) {
			if (sp_streq(spv_as_str(spv_get(relation, "status")), "resolved"))
				spv_append(resolved, spv_copy(relation));
			else
				spv_append(unresolved, spv_copy(relation));
		}
	}

	citation = standard_citation_new();
	citation->standard_id = unit->standard_id;
	citation->revision = unit->revision;
	citation->section = unit->section;
	citation->page = unit->page;
	citation->source_id = unit->source_id;

	if (standard_citation_post_init(citation) < 0)
		return NULL;

	return spv_dict_of("unit", with_citation(unit), "parent", parent, "neighbors", neighbors,
			   "resolved_cross_references", resolved,
			   "unresolved_cross_references", unresolved,
			   "citation", standard_citation_to_val(citation), NULL);
}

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
						  const char *source_id)
{
	struct standard_document_unit *unit;
	struct standard_citation *citation;

	unit = standard_store_resolve_source(self->store, standard_id, revision, source_id);

	if (!unit)
		return NULL;

	citation = standard_citation_new();
	citation->standard_id = unit->standard_id;
	citation->revision = unit->revision;
	citation->section = unit->section;
	citation->page = unit->page;
	citation->source_id = unit->source_id;

	if (standard_citation_post_init(citation) < 0)
		return NULL;

	return citation;
}
