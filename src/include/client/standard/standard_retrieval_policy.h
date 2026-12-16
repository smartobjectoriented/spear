/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a normative search ranks, and what is only kept.
 *
 * A corpus that covers every span of a document also turns every isolated
 * fragment into a document of its own: a figure label, a lone number, a
 * two-word bullet. That tail drags the average document length down and, with
 * it, the rank of the clauses a question is really about.
 *
 * So a fragment is stored, is fetchable by its identity, and is not what a
 * normative question searches. The test is about what a unit carries, never
 * about how short it is on its own: a table row, a captioned figure, a
 * heading, a formula and anything bearing a printed provision label are
 * evidence at any length.
 */

#ifndef STANDARD_STANDARD_RETRIEVAL_POLICY_H
#define STANDARD_STANDARD_RETRIEVAL_POLICY_H

#include <common/sp.h>

/**
 * @brief Number of words under which a unit, alone, is layout and not statement.
 */

#define STANDARD_RETRIEVAL_POLICY_FRAGMENT_WORDS 5

/**
 * @brief Content types a document structures deliberately.
 *
 * Their pieces are meant to be short, so shortness says nothing about whether
 * they answer a question.
 *
 * @return "TABLE", "TABLE_ROW", "TABLE_CELL", "CAPTION", "HEADING", "FORMULA"
 *         and "FIGURE"; shared, never modified.
 */

const Set *standard_retrieval_policy_structured_content(void);

/**
 * @brief Tells whether the document gives this text a name a citation could use.
 *
 * A printed provision label: "Rule 5.2-1", "Definition 3.5.1-7".
 *
 * @param text  Text of the unit; NULL reads as "".
 * @return true when a provision label is printed in the text.
 */

bool standard_retrieval_policy_carries_printed_identity(const char *text);

/**
 * @brief Tells whether there is enough here to read a statement out of.
 *
 * @param text     Text of the unit; NULL reads as "".
 * @param minimum  Fewest whitespace-separated words that make a statement;
 *                 STANDARD_RETRIEVAL_POLICY_FRAGMENT_WORDS by default.
 * @return true when the text has at least @p minimum words.
 */

bool standard_retrieval_policy_carries_sentence(const char *text, int64_t minimum);

/**
 * @brief Tells whether a normative search should rank this unit.
 *
 * Never a judgement about importance. A unit that fails this is still stored,
 * still verifiable and still fetchable by identity.
 *
 * @param text           Text of the unit; NULL reads as "".
 * @param content_type   Content type of the unit, compared in upper case; NULL
 *                       reads as "".
 * @param has_structure  Whether the store recorded a grid for the unit.
 * @param minimum        Fewest words that make a statement;
 *                       STANDARD_RETRIEVAL_POLICY_FRAGMENT_WORDS by default.
 * @return true when the unit has structure, a structured content type, a
 *         printed identity or enough words.
 */

bool standard_retrieval_policy_retrievable(const char *text, const char *content_type,
					   bool has_structure, int64_t minimum);

#endif
