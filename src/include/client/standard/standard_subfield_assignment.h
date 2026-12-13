/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which half of a word a packed 16-bit subfield sits in, when prose says so.
 *
 * Some words hold two independent quantities side by side, and each label
 * numbers its own bits from zero. Both print (15..0), and read as word-local
 * ranges they collide. The diagram alone does not say which quantity is in
 * the upper half and which in the lower.
 *
 * Several sections say it in prose, and that prose is the only authority
 * accepted here: a named quantity assigned to the upper or lower 16 bits, a
 * portion named by explicit bits expressing a quantity, a pair assigned to
 * the two halves respectively, and one bounded indirection, a rule that
 * defers to another section's rule by naming it. Nothing is measured. Where
 * the prose is absent, incomplete or contradictory the pair stays refused,
 * with the reason recorded.
 *
 * The two quantities are not one value. They share a word and nothing else,
 * so they form a packing group, each keeping its own 16-bit width.
 */

#ifndef STANDARD_STANDARD_SUBFIELD_ASSIGNMENT_H
#define STANDARD_STANDARD_SUBFIELD_ASSIGNMENT_H

#include <common/sp.h>

struct standard_document_unit;

/** @brief Version of the subfield-assignment model, bound into fingerprints. */

#define STANDARD_SUBFIELD_ASSIGNMENT_SUBFIELD_ASSIGNMENT_MODEL_VERSION \
	"normative-subfield-assignment-v1"

/** @brief Width of one packed quantity: the only packing supported. */

#define STANDARD_SUBFIELD_ASSIGNMENT_PACKED_WIDTH 16

/** @brief Number of quantities packed in one word. */

#define STANDARD_SUBFIELD_ASSIGNMENT_PACKED_MEMBERS 2

/** @brief Range {msb, lsb} both labels of a packed word declare. */

extern const int64_t standard_subfield_assignment_declared_range[2];

/** @brief Physical bits {msb, lsb} of the upper half of the word. */

extern const int64_t standard_subfield_assignment_high_bits[2];

/** @brief Physical bits {msb, lsb} of the lower half of the word. */

extern const int64_t standard_subfield_assignment_low_bits[2];

/**
 * @brief Where a projected placement came from.
 *
 * Never a stated range: the label said 15..0, and a rule elsewhere said which
 * 16 bits those are.
 */

#define STANDARD_SUBFIELD_ASSIGNMENT_NORMATIVE_SUBFIELD_ASSIGNMENT "NORMATIVE_SUBFIELD_ASSIGNMENT"

/** @brief Reasons a word's packed pair is not projected. */

#define STANDARD_SUBFIELD_ASSIGNMENT_NO_ASSIGNMENT "NO_ASSIGNMENT"
#define STANDARD_SUBFIELD_ASSIGNMENT_PARTIAL_ASSIGNMENT "PARTIAL_ASSIGNMENT"
#define STANDARD_SUBFIELD_ASSIGNMENT_SLOT_CONFLICT "SLOT_CONFLICT"
#define STANDARD_SUBFIELD_ASSIGNMENT_AMBIGUOUS_NAME_MATCH "AMBIGUOUS_NAME_MATCH"
#define STANDARD_SUBFIELD_ASSIGNMENT_NAME_NOT_MATCHED "NAME_NOT_MATCHED"
#define STANDARD_SUBFIELD_ASSIGNMENT_STATED_RANGE_CONFLICT "STATED_RANGE_CONFLICT"
#define STANDARD_SUBFIELD_ASSIGNMENT_CROSS_REFERENCE_UNRESOLVED "CROSS_REFERENCE_UNRESOLVED"
#define STANDARD_SUBFIELD_ASSIGNMENT_MEMBER_COUNT_UNSUPPORTED "MEMBER_COUNT_UNSUPPORTED"

/** @brief Which half of the physical word a packed quantity sits in. */

enum packing_slot {
	PACKING_SLOT_HIGH_SLOT,
	PACKING_SLOT_LOW_SLOT,
};

/**
 * @brief Serialized name of a packing slot.
 *
 * @param slot  Packing slot.
 * @return "HIGH_SLOT" or "LOW_SLOT".
 */

const char *packing_slot_str(enum packing_slot slot);

/**
 * @brief Gives the physical bits of a half of the word.
 *
 * @param self  Packing slot.
 * @param msb   Receives the highest bit of the half.
 * @param lsb   Receives the lowest bit of the half.
 */

void packing_slot_bits(enum packing_slot self, int64_t *msb, int64_t *lsb);

/** @brief The sentence shape an assignment was read from. */

enum assignment_form {
	ASSIGNMENT_FORM_SUBJECT_NAMED,
	ASSIGNMENT_FORM_PORTION_NAMED,
	ASSIGNMENT_FORM_RESPECTIVELY,
};

/**
 * @brief Serialized name of an assignment form.
 *
 * @param form  Assignment form.
 * @return "SUBJECT_NAMED", "PORTION_NAMED" or "RESPECTIVELY".
 */

const char *assignment_form_str(enum assignment_form form);

/**
 * @brief Reduces a quantity to its identity: its meaningful tokens, ordinals in digits.
 *
 * Bounded on purpose. Case, punctuation, units and container nouns come out;
 * "third" becomes "3" because the document writes the same quantity both
 * ways. Nothing matches on similarity, so two different quantities stay two
 * different quantities.
 *
 * @param text  Quantity name as printed, with or without its range token.
 * @return The tokens, in order.
 */

struct sp_strv *standard_subfield_assignment_normalize_quantity(const char *text);

/** @brief One rule sentence putting one named quantity in one half of a word. */

struct standard_subfield_assignment {
	const char *name;
	struct sp_strv *normalized;
	enum packing_slot slot;
	const char *source_id;
	const char *section;
	enum assignment_form form;
	int64_t statement;          /**< Index of the sentence in its unit. */
	sp_val *msb;                /**< Int, or NULL when not stated. */
	sp_val *lsb;                /**< Int, or NULL when not stated. */
};

/**
 * @brief Creates an empty assignment.
 *
 * @return A zeroed assignment with an empty token list and no bits.
 */

struct standard_subfield_assignment *standard_subfield_assignment_new(void);

/**
 * @brief Serializes an assignment.
 *
 * @param self  Assignment.
 * @return A dict with one key per field, enums as their names, tokens as a list.
 */

sp_val *standard_subfield_assignment_to_val(const struct standard_subfield_assignment *self);

/** @brief A rule defining one name as meaning another, in one section. */

struct standard_quantity_alias {
	const char *name;
	struct sp_strv *normalized;
	struct sp_strv *means;
	const char *source_id;
};

/**
 * @brief Creates an empty alias.
 *
 * @return A zeroed alias with empty token lists.
 */

struct standard_quantity_alias *standard_quantity_alias_new(void);

/** @brief One diagram label, projected into its half of the physical word. */

struct standard_packed_slot {
	const char *cell_id;
	const char *label;
	sp_val *word_index;               /**< Int, or NULL. */
	enum packing_slot slot;
	int64_t msb;
	int64_t lsb;
	int64_t declared_msb;
	int64_t declared_lsb;
	int64_t value_width;
	const char *packing_group_id;
	const char *authority;
	const char *source_id;
	const char *section;
	const char *form;                 /**< Name of the assignment form. */
	const char *cross_reference;      /**< Section the rule was borrowed from, or NULL. */
	const char *reference_source_id;  /**< Unit carrying the deferral, or NULL. */
	struct sp_strv *alias_of;         /**< Tokens of the alias that matched, or NULL. */
};

/**
 * @brief Creates an empty packed slot.
 *
 * @return A zeroed slot with no cross reference and no alias.
 */

struct standard_packed_slot *standard_packed_slot_new(void);

/**
 * @brief Serializes a packed slot.
 *
 * @param self  Packed slot.
 * @return A dict with one key per field, the slot as its name, the alias as a list or None.
 */

sp_val *standard_packed_slot_to_val(const struct standard_packed_slot *self);

/**
 * @brief Finds every slot assignment and name definition one section states.
 *
 * Only requirement text of this one section is read. A sentence that does not
 * put a named quantity in a named half is not an assignment and is ignored
 * rather than guessed at.
 *
 * @param units    Vector of struct standard_document_unit *.
 * @param section  Section whose rules are read.
 * @param aliases  Receives a vector of struct standard_quantity_alias *; may be NULL
 *                 when not wanted.
 * @return Vector of struct standard_subfield_assignment *, in reading order.
 */

struct sp_vec *standard_subfield_assignment_subfield_assignments(const struct sp_vec *units,
		const char *section, struct sp_vec **aliases);

/**
 * @brief Lists the sections this one's rules explicitly defer to, in reading order.
 *
 * A deferral is only a pointer, so the sentence carrying it need not be typed
 * as a requirement; the target section's rules remain requirement-gated.
 *
 * @param units    Vector of struct standard_document_unit *.
 * @param section  Section whose text is read.
 * @return The section numbers referred to, each once, the section itself left out.
 */

struct sp_strv *standard_subfield_assignment_referenced_sections(const struct sp_vec *units,
		const char *section);

/**
 * @brief Projects a word's two packed quantities, or says why it cannot be done.
 *
 * The diagram supplies the pair; the prose supplies the halves. Both must be
 * unambiguous, and a physical range the label states outright always wins.
 *
 * @param bitfield      Bitfield candidate payload (dict); "bit_labels" is read.
 * @param table         Table payload (dict) with its "rows" and their "cells".
 * @param units         Vector of struct standard_document_unit *.
 * @param associations  Dict of cell id to word number (int or None).
 * @param section       Section whose rules apply.
 * @param word_width    Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
 * @param refusals      Receives a list of dicts ("word_index", "cell_ids", "reason",
 *                      "detail"); may be NULL when not wanted.
 * @return Map of cell id to struct standard_packed_slot *; NULL with a pending error
 *         on failure.
 * @exception KeyError when the table, a row, a cell or a bit label lacks a required key.
 */

struct sp_map *standard_subfield_assignment_packed_slot_projection(const sp_val *bitfield,
		const sp_val *table, const struct sp_vec *units, const sp_val *associations,
		const char *section, int64_t word_width, sp_val **refusals);

#endif
