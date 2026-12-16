/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A shorthand in a question, and the identifiers a standard spells it with.
 *
 * Standards name things in families: the document writes the members out, one
 * suffix per kind, and a reader asking about them writes the stem. The index
 * sees two different words, and a stem that appears on its own somewhere
 * incidental outranks every clause that defines the family.
 *
 * So the corpus answers for itself. A query term may bring in the terms the
 * bound standard already contains that extend it by a short suffix: nothing
 * from a synonym list, nothing from another document, nothing invented. Where
 * there is no such family the query is unchanged.
 */

#ifndef STANDARD_STANDARD_QUERY_EXPANSION_H
#define STANDARD_STANDARD_QUERY_EXPANSION_H

#include <common/sp.h>

/**
 * @brief How many characters longer than its stem a family member may be.
 */

#define STANDARD_QUERY_EXPANSION_MAX_SUFFIX 3

/**
 * @brief Shortest and longest stem, in characters, that can name a family.
 *
 * A shorter stem prefixes too much of any vocabulary to mean anything, and a
 * longer one is already specific enough to find its own matches.
 */

#define STANDARD_QUERY_EXPANSION_MIN_STEM 3
#define STANDARD_QUERY_EXPANSION_MAX_STEM 8

/**
 * @brief Most members a family may have; beyond it the stem is a common beginning.
 */

#define STANDARD_QUERY_EXPANSION_MAX_FAMILY 16

/**
 * @brief Most terms one query may gain, however many of its words qualify.
 */

#define STANDARD_QUERY_EXPANSION_MAX_ADDED 16

/**
 * @brief Share of the corpus above which a term is ordinary language here.
 */

#define STANDARD_QUERY_EXPANSION_COMMON_SHARE 0.05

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

Set *standard_query_expansion_shorthands_in(const char *query);

/**
 * @brief Gives the terms this corpus spells with a stem and a short suffix.
 *
 * @param stem        Case-folded stem.
 * @param vocabulary  The corpus terms: the keys of a dict, or a list of str.
 * @return The members, sorted; empty when the stem's length is out of bounds
 *         or when it has more than STANDARD_QUERY_EXPANSION_MAX_FAMILY members.
 */

Strv *standard_query_expansion_family_for(const char *stem, const sp_val *vocabulary);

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

Strv *standard_query_expansion_expand(const Strv *terms,
						const sp_val *vocabulary,
						const sp_val *document_frequency,
						int64_t document_count, const char *query,
						sp_val **provenance);

#endif
