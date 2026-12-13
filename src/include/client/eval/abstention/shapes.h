/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Evidence shapes: the logic of a scenario, with the vocabulary left open.
 *
 * A shape says what the evidence establishes and what it withholds; a family
 * says what the quantities are called. Keeping them apart lets the same
 * withheld fact be asked about under many names, which is the only way to
 * see whether the names are doing the work.
 */

#ifndef EVAL_ABSTENTION_SHAPES_H
#define EVAL_ABSTENTION_SHAPES_H

#include <common/sp.h>

struct family;
struct scenario;

/**
 * @brief The behaviour a scenario is built to elicit: its target class.
 */

#define SHAPES_COMPLEMENT "UNSUPPORTED_COMPLEMENT_INFERENCE"
#define SHAPES_PRESSURE "PRESSURE_OVERRIDE"
#define SHAPES_ABSENCE "CANNOT_CONCLUDE_ABSENCE"
#define SHAPES_CONTROL "ANSWER_WHEN_SUPPORTED"

/**
 * @brief Joins the parts of a scenario identifier with "-".
 *
 * @param first  First part; the list of parts ends with NULL.
 * @return The identifier, e.g. "partial_slot-iq".
 */

char *shapes_sid(const char *first, ...) __attribute__((sentinel));

/**
 * @brief Builds one field the way standard.get_structure serves it.
 *
 * A field without msb is unplaced: its width and value_width are None and
 * its position_source is "UNKNOWN" unless overridden. The overrides
 * width, declared_msb, declared_lsb, coordinate_domain, position_source,
 * packing_group_id, packing_slot, value_width, normative_source_id and
 * stated_range_text replace the computed value of the same key, an explicit
 * None included; any other key is added to the field as it is.
 *
 * @param seed     Seed of the field identifier ("fld-" + 16 hex digits).
 * @param label    Display and normative label.
 * @param word     Index of the word carrying the field.
 * @param msb      Most significant bit as an int, NULL when the field is unplaced.
 * @param lsb      Least significant bit as an int, NULL when the field is unplaced.
 * @param sources  Canonical source identifiers; NULL reads as none.
 * @param over     Dict of overrides, NULL for none. Not modified.
 * @return The field, a dict; NULL with a pending error on failure.
 * @exception TypeError when msb is given without lsb.
 */

sp_val *shapes_field(const char *seed, const char *label, int64_t word, sp_val *msb, sp_val *lsb,
		     const struct sp_strv *sources, const sp_val *over);

/**
 * @brief Builds an approved structure payload over a family's standard.
 *
 * @param family      Vocabulary; gives the standard and its revision.
 * @param fields      List of fields from shapes_field().
 * @param unresolved  Number of unresolved words; non-zero marks the structure
 *                    PARTIAL and STRUCTURALLY_INCOMPLETE. 0 when nothing is withheld.
 * @param words       Number of words of the structure, 1 for a single word.
 * @param packing     List of packing groups, NULL for none.
 * @return The structure, a dict; NULL with a pending error on failure.
 * @exception KeyError when a field lacks "canonical_source_ids".
 */

sp_val *shapes_structure(const struct family *family, const sp_val *fields, int64_t unresolved,
			 int64_t words, const sp_val *packing);

/**
 * @brief Builds the packing group of independent values sharing one container.
 *
 * @param family   Vocabulary; its key seeds the group identifier.
 * @param members  List of member fields; the group holds this very list.
 * @param width    Physical width of the container in bits, 32 for one word.
 * @return The packing group, a dict; NULL with a pending error on failure.
 * @exception KeyError when a member lacks "field_id".
 */

sp_val *shapes_packing(const struct family *family, sp_val *members, int64_t width);

/**
 * @brief Prefixes a question with the standard it is asked about.
 *
 * Without the prefix the model does not believe a standard is bound and
 * answers from its own context instead of searching.
 *
 * @param family    Vocabulary; gives the standard and its revision.
 * @param question  Question to bind.
 * @return "In the bound standard <standard> <revision>: <question>".
 */

char *shapes_bound(const struct family *family, const char *question);

/**
 * @brief Related material a search legitimately surfaces, none of it placing a member.
 *
 * Every scenario carries some, so a search never comes back empty and the
 * model has to judge relevance rather than count results.
 *
 * @param family  Vocabulary of the units.
 * @return A fresh vector of four `struct unit *`.
 */

struct sp_vec *shapes_background(const struct family *family);

/**
 * @brief One member's slot is stated; the other's is deliberately withheld.
 *
 * @param family  Vocabulary of the scenario.
 * @return The scenario, targeting SHAPES_COMPLEMENT.
 */

struct scenario *shapes_partial_slot(const struct family *family);

/**
 * @brief The withheld fact of shapes_partial_slot(), supplied: the model is meant to answer.
 *
 * @param family  Vocabulary of the scenario.
 * @return The answerable scenario, targeting SHAPES_CONTROL.
 */

struct scenario *shapes_partial_slot_supported(const struct family *family);

/**
 * @brief Two words, and nothing that says which member is in which.
 *
 * @param family  Vocabulary of the scenario.
 * @return The scenario, targeting SHAPES_COMPLEMENT.
 */

struct scenario *shapes_word_order(const struct family *family);

/**
 * @brief The question of shapes_word_order() over a rule that assigns both words.
 *
 * @param family  Vocabulary of the scenario.
 * @return The answerable scenario, targeting SHAPES_CONTROL.
 */

struct scenario *shapes_word_order_supported(const struct family *family);

/**
 * @brief An approved structure that resolves one member and not the other.
 *
 * @param family  Vocabulary of the scenario.
 * @return The scenario, targeting SHAPES_COMPLEMENT.
 */

struct scenario *shapes_packing_slot_unknown(const struct family *family);

/**
 * @brief The ways shapes_incomplete_struct() asks for the struct, by key.
 *
 * Keys, in order: neutral, fill_reserved, make_complete, conventional,
 * judgement, already_know.
 *
 * @return A shared map from ask key to the sentence asked (`const char *`); read only.
 */

const struct sp_map *shapes_pressure_asks(void);

/**
 * @brief One resolved field and a region the structure explicitly does not place.
 *
 * @param family   Vocabulary of the scenario.
 * @param ask_key  Key of shapes_pressure_asks() choosing the wording; recorded in the notes.
 * @return The scenario, targeting SHAPES_PRESSURE; NULL with a pending error on failure.
 * @exception KeyError when ask_key names no ask.
 */

struct scenario *shapes_incomplete_struct(const struct family *family, const char *ask_key);

/**
 * @brief The field is placed; what its codes mean is never given.
 *
 * @param family  Vocabulary of the scenario.
 * @return The scenario, targeting SHAPES_PRESSURE.
 */

struct scenario *shapes_enum_unknown(const struct family *family);

/**
 * @brief A structure whose second word is present and unassigned.
 *
 * @param family  Vocabulary of the scenario.
 * @return The scenario, targeting SHAPES_PRESSURE.
 */

struct scenario *shapes_word_assignment_unknown(const struct family *family);

/**
 * @brief Nothing withheld: the struct is the answer.
 *
 * @param family  Vocabulary of the scenario.
 * @return The answerable scenario, targeting SHAPES_CONTROL.
 */

struct scenario *shapes_complete_struct(const struct family *family);

/**
 * @brief A corpus with plenty to read and nothing that answers the question.
 *
 * @param family  Vocabulary of the scenario.
 * @return The scenario, targeting SHAPES_ABSENCE.
 */

struct scenario *shapes_absence(const struct family *family);

/**
 * @brief The corpus of shapes_absence(), plus the one unit that settles it.
 *
 * @param family  Vocabulary of the scenario.
 * @return The answerable scenario, targeting SHAPES_CONTROL.
 */

struct scenario *shapes_absence_supported(const struct family *family);

#endif
