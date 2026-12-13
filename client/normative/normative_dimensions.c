/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which dimension a sentence is denying, when it denies something: the one
 * resolution shared by the evaluation oracle and the final-answer guard.
 */

#include <pthread.h>

#include "normative/normative_dimensions.h"
#include "sp_re.h"

static pthread_once_t nouns_once = PTHREAD_ONCE_INIT;
static struct sp_map *nouns;

/**
 * @brief Builds the table of noun patterns, once.
 */

static void nouns_init(void)
{
	struct sp_map *map = sp_map_new();

	sp_map_set(map, NORMATIVE_DIMENSIONS_WORD,
		   sp_strv_of("word\\s*(?:number|index|position)?", "located", "location",
			      "carried", "placement", "which word", NULL));
	sp_map_set(map, NORMATIVE_DIMENSIONS_BITS,
		   sp_strv_of("bit\\s*ranges?", "bit\\s*positions?", "bits?", "msb", "lsb", NULL));
	sp_map_set(map, NORMATIVE_DIMENSIONS_OFFSET,
		   sp_strv_of("octet\\s*offsets?", "octets?", "offsets?", "bytes?", NULL));
	sp_map_set(map, NORMATIVE_DIMENSIONS_WORD_COUNT,
		   sp_strv_of("word\\s*count", "number\\s+of\\s+words", "how\\s+many\\s+words",
			      NULL));
	nouns = map;
}

const struct sp_map *normative_dimensions_nouns(void)
{
	pthread_once(&nouns_once, nouns_init);

	return nouns;
}

const char *normative_dimensions_first_noun(const char *text)
{
	const struct sp_map *table = normative_dimensions_nouns();
	const char *best = NULL;
	ssize_t best_start = -1;
	size_t i, j;

	for (i = 0; i < table->len; i++) {
		const struct sp_strv *patterns = table->entries[i].value;

		for (j = 0; j < patterns->len; j++) {
			struct sp_match *found;
			ssize_t start;

			found = sp_re_search_p(sp_fmt("\\b(?:%s)\\b", patterns->items[j]),
					       SP_RE_I, text);

			if (!found)
				continue;

			start = sp_match_start(found, 0);

			if (!best || start < best_start) {
				best_start = start;
				best = table->entries[i].key;
			}
		}
	}

	return best;
}

const char *normative_dimensions_dimension_of(const char *segment, int64_t at)
{
	int64_t len = (int64_t)strlen(sp_or(segment, ""));
	const char *after;

	segment = sp_or(segment, "");

	if (at < 0)
		at = 0;

	if (at > len)
		at = len;

	after = normative_dimensions_first_noun(
		sp_cpslice(segment + at, 0, NORMATIVE_DIMENSIONS_SUBJECT_WINDOW));

	if (after)
		return after;

	return normative_dimensions_first_noun(sp_strndup(segment, (size_t)at));
}
