/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a normative search ranks, and what is only kept: a unit is ranked for
 * what it carries (structure, a printed provision label, a statement), never
 * for how long it is.
 */

#include <client/standard/standard_retrieval_policy.h>

#include <common/sp.h>
#include <common/sp_re.h>

/**
 * @brief Gives the pattern of a printed provision label.
 *
 * The kinds are the ones a specification-style document numbers its
 * provisions with; no document is assumed to use all of them.
 *
 * @return The compiled pattern.
 */

static Re *labelled(void)
{
	return Re::compile(
		"\\b(?:Rule|Recommendation|Permission|Observation|Definition|Requirement)"
		"\\s+\\d+(?:\\.\\d+)*-\\d+",
		SP_RE_I);
}

/**
 * @brief Tells whether the document gives this text a name a citation could use.
 *
 * A printed provision label: "Rule 5.2-1", "Definition 3.5.1-7".
 *
 * @param text  Text of the unit; NULL reads as "".
 * @return true when a provision label is printed in the text.
 */

bool standard_retrieval_policy_carries_printed_identity(const char *text)
{
	return labelled()->search(sp_or(text, "")) != NULL;
}

/**
 * @brief Tells whether there is enough here to read a statement out of.
 *
 * @param text     Text of the unit; NULL reads as "".
 * @param minimum  Fewest whitespace-separated words that make a statement;
 *                 STANDARD_RETRIEVAL_POLICY_FRAGMENT_WORDS by default.
 * @return true when the text has at least @p minimum words.
 */

bool standard_retrieval_policy_carries_sentence(const char *text, int64_t minimum)
{
	return (int64_t)sp_split(sp_or(text, ""), NULL)->len >= minimum;
}
