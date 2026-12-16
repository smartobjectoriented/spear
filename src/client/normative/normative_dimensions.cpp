/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which dimension a sentence is denying, when it denies something: the one
 * resolution shared by the evaluation oracle and the final-answer guard.
 */

#include <pthread.h>

#include <client/normative/normative_dimensions.h>
#include <common/sp_re.h>

static pthread_once_t nouns_once = PTHREAD_ONCE_INIT;
static Map *nouns;

/**
 * @brief Builds the table of noun patterns, once.
 */

static void nouns_init(void)
{
	Map *map = Map::create();

	map->set(NORMATIVE_DIMENSIONS_WORD,
		   Strv::of("word\\s*(?:number|index|position)?", "located", "location",
			      "carried", "placement", "which word", NULL));
	map->set(NORMATIVE_DIMENSIONS_BITS,
		   Strv::of("bit\\s*ranges?", "bit\\s*positions?", "bits?", "msb", "lsb", NULL));
	map->set(NORMATIVE_DIMENSIONS_OFFSET,
		   Strv::of("octet\\s*offsets?", "octets?", "offsets?", "bytes?", NULL));
	map->set(NORMATIVE_DIMENSIONS_WORD_COUNT,
		   Strv::of("word\\s*count", "number\\s+of\\s+words", "how\\s+many\\s+words",
			      NULL));
	nouns = map;
}

/**
 * @brief How each dimension is spoken about.
 *
 * The order inside a dimension does not matter; what matters is which
 * dimension is named earliest in a text.
 *
 * @return Map from a dimension to its noun patterns (Strv * of regular
 *         expression sources), dimensions in declaration order.
 */

const Map *normative_dimensions_nouns(void)
{
	pthread_once(&nouns_once, nouns_init);

	return nouns;
}

/**
 * @brief Finds the dimension named earliest in a text.
 *
 * @param text  Text to read; NULL reads as empty.
 * @return One of the NORMATIVE_DIMENSIONS_* names, or NULL when none is named.
 */

const char *normative_dimensions_first_noun(const char *text)
{
	const Map *table = normative_dimensions_nouns();
	const char *best = NULL;
	ssize_t best_start = -1;
	size_t i, j;

	for (i = 0; i < table->len; i++) {
		const Strv *patterns = static_cast<const Strv*>(table->entries[i].value);

		for (j = 0; j < patterns->len; j++) {
			Match *found;
			ssize_t start;

			found = Re::search_p(sp_fmt("\\b(?:%s)\\b", patterns->items[j]),
					       SP_RE_I, text);

			if (!found)
				continue;

			start = Match::start(found, 0);

			if (!best || start < best_start) {
				best_start = start;
				best = table->entries[i].key;
			}
		}
	}

	return best;
}

/**
 * @brief Tells which dimension the denial ending at an offset is talking about.
 *
 * The subject may sit on either side of the denial. What follows it wins,
 * within the subject window, because that is where an object goes; failing
 * that the clause is read from its head, the noun it opens with.
 *
 * @param segment  Sentence or clause holding the denial.
 * @param at       Byte offset in segment where the denial ends.
 * @return One of the NORMATIVE_DIMENSIONS_* names, or NULL when none is named.
 */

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
