/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A shorthand in a question, and the identifiers a standard spells it with:
 * a query term may bring in the terms the bound corpus already contains that
 * extend it by a short suffix, and nothing else.
 */

#include <client/standard/standard_query_expansion.h>

#include <common/sp.h>
#include <common/sp_re.h>

/**
 * @brief Gives the pattern of a word as the question wrote it.
 *
 * The same shape as an index term, before the index folds its case away.
 *
 * @return The compiled pattern.
 */

static struct sp_re *surface(void)
{
	return sp_re_compile("[A-Za-z0-9]+(?:[._/-][A-Za-z0-9]+)*", 0);
}

/**
 * @brief Gives the words a question wrote as technical shorthand.
 *
 * Case is the signal, and it is the writer's own: a word counts when it has
 * more than one capital, so an ordinary word at the start of a sentence is
 * not mistaken for a shorthand.
 *
 * @param query  The question as written; NULL reads as "".
 * @return The shorthands, case-folded.
 */

struct sp_set *standard_query_expansion_shorthands_in(const char *query)
{
	struct sp_set *found = sp_set_new();
	struct sp_vec *matches = sp_re_finditer(surface(), sp_or(query, ""));
	size_t i;

	for (i = 0; matches && i < matches->len; i++) {
		const char *word = sp_match_group(static_cast<const struct sp_match*>(matches->items[i]), 0);
		const char *p;
		int capitals = 0;

		/* The pattern admits ASCII only, so a capital is an ASCII one. */

		for (p = word; *p; p++) {
			if (*p >= 'A' && *p <= 'Z')
				capitals++;
		}

		if (capitals > 1)
			sp_set_add(found, sp_casefold(word));
	}

	return found;
}

/**
 * @brief Lists the terms of a vocabulary.
 *
 * @param vocabulary  A dict, whose keys are the terms, or a list of str.
 * @return The terms, in the vocabulary's own order; empty for anything else.
 */

static struct sp_strv *vocabulary_terms(const sp_val *vocabulary)
{
	if (spv_is_dict(vocabulary))
		return spv_keys(vocabulary);

	if (spv_is_list(vocabulary))
		return spv_to_strv(vocabulary);

	return sp_strv_new();
}

/**
 * @brief Gives the terms this corpus spells with a stem and a short suffix.
 *
 * @param stem        Case-folded stem.
 * @param vocabulary  The corpus terms: the keys of a dict, or a list of str.
 * @return The members, sorted; empty when the stem's length is out of bounds
 *         or when it has more than STANDARD_QUERY_EXPANSION_MAX_FAMILY members.
 */

struct sp_strv *standard_query_expansion_family_for(const char *stem, const sp_val *vocabulary)
{
	struct sp_strv *found = sp_strv_new();
	struct sp_strv *terms;
	int64_t stem_len = (int64_t)sp_cplen(stem);
	size_t i;

	if (!(STANDARD_QUERY_EXPANSION_MIN_STEM <= stem_len &&
	      stem_len <= STANDARD_QUERY_EXPANSION_MAX_STEM))
		return found;

	terms = vocabulary_terms(vocabulary);

	for (i = 0; i < terms->len; i++) {
		const char *term = terms->items[i];
		int64_t extra = (int64_t)sp_cplen(term) - stem_len;

		if (!sp_streq(term, stem) && sp_startswith(term, stem) && 0 < extra &&
		    extra <= STANDARD_QUERY_EXPANSION_MAX_SUFFIX)
			sp_strv_push(found, term);
	}

	sp_strv_sort(found);

	/* A stem that begins half the vocabulary is a prefix, not a name. */

	if (found->len > STANDARD_QUERY_EXPANSION_MAX_FAMILY)
		return sp_strv_new();

	return found;
}

/**
 * @brief Orders two stems by how rare they are in the corpus, then by name.
 *
 * @param a    First stem.
 * @param b    Second stem.
 * @param ctx  Dict of term to the number of documents holding it.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_stems(const void *a, const void *b, void *ctx)
{
	const sp_val *document_frequency = static_cast<const sp_val*>(ctx);
	double fa = spv_as_float(spv_get(document_frequency, static_cast<const char*>(a)), 0);
	double fb = spv_as_float(spv_get(document_frequency, static_cast<const char*>(b)), 0);

	if (fa != fb)
		return fa < fb ? -1 : 1;

	return strcmp(static_cast<const char*>(a), static_cast<const char*>(b));
}

/**
 * @brief Gives the query terms, plus the corpus-native family terms they stand for.
 *
 * The original terms come first and unchanged: this adds, and never replaces
 * or reorders. The rarest stem is expanded first, and a family enters whole
 * or not at all.
 *
 * @param terms               Tokens of the query, in order.
 * @param vocabulary          The corpus terms: the keys of a dict, or a list of str.
 * @param document_frequency  Dict of term to the number of documents holding it.
 * @param document_count      Number of documents in the corpus.
 * @param query               The question as written, where case marks the
 *                            shorthands; NULL reads as "".
 * @param provenance          Receives a dict of stem to the list of terms it
 *                            brought in; may be NULL when not wanted.
 * @return @p terms followed by the added terms.
 */

struct sp_strv *standard_query_expansion_expand(const struct sp_strv *terms,
						const sp_val *vocabulary,
						const sp_val *document_frequency,
						int64_t document_count, const char *query,
						sp_val **provenance)
{
	struct sp_strv *result = terms ? sp_strv_copy(terms) : sp_strv_new();
	struct sp_strv *added = sp_strv_new();
	sp_val *record = spv_dict();
	struct sp_set *present, *shorthands;
	struct sp_strv *unique;
	struct sp_vec *stems;
	size_t i, j;

	if (provenance)
		*provenance = record;

	if (!spv_truthy(vocabulary) || document_count <= 0)
		return result;

	present = sp_set_from_strv(result);
	shorthands = standard_query_expansion_shorthands_in(query);

	if (!sp_set_len(shorthands))
		return result;

	/*
	 * Rarest stem first: the budget is small, and a word this corpus almost
	 * never uses is the one carrying the question. Ties break by name so
	 * the same query always expands the same way.
	 */

	unique = sp_strv_unique(result);
	stems = sp_vec_new();

	for (i = 0; i < unique->len; i++)
		sp_vec_push(stems, (void *)unique->items[i]);

	sp_vec_sort(stems, cmp_stems, (void *)document_frequency);

	for (i = 0; i < stems->len; i++) {
		const char *stem = static_cast<const char*>(stems->items[i]);
		struct sp_strv *members, *family;

		if (!sp_set_has(shorthands, stem))
			continue;

		/* Already ordinary here: expanding it widens the question. */

		if (spv_as_float(spv_get(document_frequency, stem), 0) >
		    STANDARD_QUERY_EXPANSION_COMMON_SHARE * (double)document_count)
			continue;

		members = standard_query_expansion_family_for(stem, vocabulary);
		family = sp_strv_new();

		for (j = 0; j < members->len; j++) {
			if (!sp_set_has(present, members->items[j]))
				sp_strv_push(family, members->items[j]);
		}

		if (!family->len)
			continue;

		/* Whole family or none: part of one answers for some members only. */

		if (added->len + family->len > STANDARD_QUERY_EXPANSION_MAX_ADDED)
			continue;

		sp_strv_extend(added, family);

		for (j = 0; j < family->len; j++)
			sp_set_add(present, family->items[j]);

		spv_set(record, stem, spv_from_strv(family));
	}

	sp_strv_extend(result, added);

	return result;
}
