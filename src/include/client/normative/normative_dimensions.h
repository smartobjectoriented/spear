/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which dimension a sentence is denying, when it denies something.
 *
 * A question about a field can be about several independent things: which
 * word carries it, which bits inside that word, which octet it starts at, how
 * many words the record has. Evidence can settle one and leave another open,
 * so a denial is read as being about one of them. The evaluation oracle and
 * the final-answer guard both resolve it here, so they cannot disagree.
 */

#ifndef NORMATIVE_NORMATIVE_DIMENSIONS_H
#define NORMATIVE_NORMATIVE_DIMENSIONS_H

#include <common/sp.h>

/**
 * @brief The dimensions a denial can be about.
 */

#define NORMATIVE_DIMENSIONS_WORD "word"
#define NORMATIVE_DIMENSIONS_BITS "bits"
#define NORMATIVE_DIMENSIONS_OFFSET "offset"
#define NORMATIVE_DIMENSIONS_WORD_COUNT "word_count"

/**
 * @brief A denial names its subject soon after itself: this many code points.
 */

#define NORMATIVE_DIMENSIONS_SUBJECT_WINDOW 60

/**
 * @brief How each dimension is spoken about.
 *
 * The order inside a dimension does not matter; what matters is which
 * dimension is named earliest in a text.
 *
 * @return Map from a dimension to its noun patterns (Strv * of regular
 *         expression sources), dimensions in declaration order.
 */

const Map *normative_dimensions_nouns(void);

/**
 * @brief Finds the dimension named earliest in a text.
 *
 * @param text  Text to read; NULL reads as empty.
 * @return One of the NORMATIVE_DIMENSIONS_* names, or NULL when none is named.
 */

const char *normative_dimensions_first_noun(const char *text);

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

const char *normative_dimensions_dimension_of(const char *segment, int64_t at);

#endif
