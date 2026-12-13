/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Normative facts a fetched source unit states outright.
 *
 * Reading facts out of prose in general is refused elsewhere, for good
 * reasons. What is done here is narrower: a numbered requirement is split out
 * by the repository's own statement splitter, and a closed set of clause
 * patterns is matched against it. Each pattern is anchored on the normative
 * verb and captures one determiner-led subject and one number. A statement
 * that fits no pattern yields nothing; there is no fallback reading.
 *
 * Every fact carries the source unit, section, page and statement it came out
 * of, because a fact the guard cannot attribute is not evidence.
 */

#ifndef EVIDENCE_EVIDENCE_FETCH_H
#define EVIDENCE_EVIDENCE_FETCH_H

#include <common/sp.h>

/**
 * @brief Gives the modalities that require rather than describe.
 *
 * @return The shared set ("Rule", "Requirement"), never modified.
 */

const struct sp_set *evidence_fetch_normative_modalities(void);

/**
 * @brief The fact classes, as stored in `fact_class`.
 */

#define EVIDENCE_FETCH_FIELD_OFFSET "FIELD_OFFSET"
#define EVIDENCE_FETCH_FIELD_LENGTH "FIELD_LENGTH"
#define EVIDENCE_FETCH_FIELD_WORD_INDEX "FIELD_WORD_INDEX"
#define EVIDENCE_FETCH_FIELD_RANGE "FIELD_RANGE"
#define EVIDENCE_FETCH_RECORD_LENGTH "RECORD_LENGTH"
#define EVIDENCE_FETCH_RECORD_WORD_COUNT "RECORD_WORD_COUNT"
#define EVIDENCE_FETCH_MEMBERSHIP "MEMBERSHIP"

/**
 * @brief Reads a count the document wrote as digits or as a word.
 *
 * @param text  The count; NULL reads as "". Case and surrounding blanks are ignored.
 * @return The count as an int value; NULL when the text is neither digits nor
 *         one of the accepted number words.
 */

sp_val *evidence_fetch_number(const char *text);

/**
 * @brief One fact, and exactly where it was stated.
 *
 * The numeric fields are int values, NULL when the statement did not give
 * them.
 */

struct normative_fact {
	const char *fact_class; /**< One of the EVIDENCE_FETCH_ fact classes. */
	const char *label;      /**< The subject, as the document wrote it. */
	const char *source_id;
	const char *section;
	sp_val *page;           /**< As the fetched unit carried it; may be NULL. */
	const char *statement;  /**< Identifier of the numbered statement. */
	const char *span;       /**< The matched text. */
	sp_val *offset;
	sp_val *length;
	sp_val *word_index;
	sp_val *msb;
	sp_val *lsb;
	sp_val *octets;
	sp_val *words;
	sp_val *word_width;
};

/**
 * @brief Creates a fact with none of its numeric fields set.
 *
 * @param fact_class  One of the EVIDENCE_FETCH_ fact classes.
 * @param label       The subject.
 * @param source_id   Source unit the statement was read from.
 * @param section     Section of that unit.
 * @param page        Page of that unit; may be NULL.
 * @param statement   Identifier of the numbered statement.
 * @param span        The matched text.
 * @return The fact.
 */

struct normative_fact *normative_fact_new(const char *fact_class, const char *label,
					  const char *source_id, const char *section, sp_val *page,
					  const char *statement, const char *span);

/**
 * @brief Gives the key two spellings of the same label share.
 *
 * @param self  The fact.
 * @return The label in lower case with everything but letters and digits removed.
 */

char *normative_fact_key(const struct normative_fact *self);

/**
 * @brief Gives where the fact was stated.
 *
 * @param self  The fact.
 * @return A dict with "source_id", "section", "page", "statement" and "span".
 */

sp_val *normative_fact_provenance(const struct normative_fact *self);

/**
 * @brief Where the statement being read came from.
 */

struct evidence_fetch_origin {
	const char *source_id;
	const char *section;
	sp_val *page; /**< May be NULL. */
};

/**
 * @brief Creates an origin with "" strings and no page.
 *
 * @return The origin.
 */

struct evidence_fetch_origin *evidence_fetch_origin_new(void);

/**
 * @brief Gives every fact one numbered requirement states, and nothing more.
 *
 * @param text          Body of the statement, without its numbered head.
 * @param origin        Where the statement came from.
 * @param statement_id  Identifier of the statement; "" by default.
 * @param modality      Its modality; a statement outside
 *                      evidence_fetch_normative_modalities() states no fact.
 * @return The facts (struct normative_fact *), in the order the patterns are tried.
 */

struct sp_vec *evidence_fetch_statement_facts(const char *text,
					      const struct evidence_fetch_origin *origin,
					      const char *statement_id, const char *modality);

/**
 * @brief Gives every normative fact a standard.fetch result states outright.
 *
 * @param payload  The tool's result, in either shape it returns: a dict with a
 *                 "unit", or the unit itself.
 * @return The facts (struct normative_fact *); empty when the payload carries
 *         no unit text.
 */

struct sp_vec *evidence_fetch_unit_facts(const sp_val *payload);

/**
 * @brief Gives the ranges a fetched diagram line prints beside a name.
 *
 * The repository's own stated-range parser decides what counts. A diagram
 * range is local to its word: it establishes a width, never a physical
 * position.
 *
 * @param payload  The tool's result, as for evidence_fetch_unit_facts().
 * @return The accepted ranges (struct parsed_bit_range *), in reading order.
 */

struct sp_vec *evidence_fetch_diagram_ranges(const sp_val *payload);

#endif
