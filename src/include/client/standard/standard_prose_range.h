/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bit positions a standard states in a rule instead of in its diagram.
 *
 * A packet diagram usually writes a field's range beside its name. Sometimes
 * it prints only the name and leaves the bits to a numbered rule in the
 * surrounding text.
 *
 * Reading bit ranges out of prose in general is refused: sentences carry
 * radix points, scales, figure numbers and counts that all look like ranges.
 * This module does something narrower. It links a range the document already
 * states in a normative rule to a field the diagram already shows, and only
 * when the rule names that field, names its word, and leaves no room for a
 * second reading. A link is evidence about one named field, not a licence to
 * read bits out of sentences.
 */

#ifndef STANDARD_STANDARD_PROSE_RANGE_H
#define STANDARD_STANDARD_PROSE_RANGE_H

#include <common/sp.h>

struct standard_document_unit;

/** @brief Version of the prose-range model, bound into link fingerprints. */

#define STANDARD_PROSE_RANGE_PROSE_RANGE_MODEL_VERSION "normative-prose-ranges-v1"

/** @brief Reasons a statement is refused as a link. */

#define STANDARD_PROSE_RANGE_NOT_NORMATIVE "NOT_NORMATIVE"
#define STANDARD_PROSE_RANGE_NO_CANONICAL_PROVENANCE "NO_CANONICAL_PROVENANCE"
#define STANDARD_PROSE_RANGE_NO_QUOTED_FIELD_NAME "NO_QUOTED_FIELD_NAME"
#define STANDARD_PROSE_RANGE_MULTIPLE_RANGES_IN_STATEMENT "MULTIPLE_RANGES_IN_STATEMENT"
#define STANDARD_PROSE_RANGE_MULTIPLE_NAMES_IN_STATEMENT "MULTIPLE_NAMES_IN_STATEMENT"
#define STANDARD_PROSE_RANGE_NAME_TOO_SHORT "NAME_TOO_SHORT"
#define STANDARD_PROSE_RANGE_NAME_MATCHES_NO_FIELD "NAME_MATCHES_NO_FIELD"
#define STANDARD_PROSE_RANGE_NAME_AMBIGUOUS "NAME_AMBIGUOUS"
#define STANDARD_PROSE_RANGE_FIELD_HAS_LOCAL_RANGE "FIELD_HAS_LOCAL_RANGE"
#define STANDARD_PROSE_RANGE_COMPETING_NORMATIVE_RANGES "COMPETING_NORMATIVE_RANGES"
#define STANDARD_PROSE_RANGE_SECTION_MISMATCH "SECTION_MISMATCH"
#define STANDARD_PROSE_RANGE_PROSE_RANGE_WORD_UNRESOLVED "PROSE_RANGE_WORD_UNRESOLVED"
#define STANDARD_PROSE_RANGE_RANGE_EXCEEDS_WORD_WIDTH "RANGE_EXCEEDS_WORD_WIDTH"

/**
 * @brief Modalities a statement must carry before its numbers may position a field.
 *
 * A recommendation or an example describes; only a requirement requires.
 *
 * @return The set of accepted content-type names.
 */

const struct sp_set *standard_prose_range_normative_modalities(void);

/** @brief How a rule's quoted name was matched to a diagram field. */

enum match_method {
	MATCH_METHOD_EXACT_NORMALIZED_NAME,
};

/**
 * @brief Serialized name of a match method.
 *
 * @param method  Match method.
 * @return "EXACT_NORMALIZED_NAME".
 */

const char *match_method_str(enum match_method method);

/** @brief Whether a rule's range was tied to a field. */

enum link_status {
	LINK_STATUS_LINKED,
	LINK_STATUS_REJECTED,
};

/**
 * @brief Serialized name of a link status.
 *
 * @param status  Link status.
 * @return "LINKED" or "REJECTED".
 */

const char *link_status_str(enum link_status status);

/**
 * @brief Reduces a field name to what two spellings of it must share.
 *
 * Case, spacing and punctuation only, plus the noun "field"/"subfield" which
 * the prose adds and the diagram usually does not. Nothing guesses at
 * meaning: two names match or they do not.
 *
 * @param text  Field name as printed.
 * @return The normalized name.
 */

char *standard_prose_range_normalize_field_name(const char *text);

/** @brief One numbered statement of a unit's text. */

struct standard_prose_range_statement {
	int64_t index;     /**< Position among the split pieces, empty ones counted. */
	const char *text;
};

/**
 * @brief Splits a text into its numbered statements, so a range cannot cross rules.
 *
 * @param text  Text of one unit.
 * @return Vector of struct standard_prose_range_statement *, empty pieces left out.
 */

struct sp_vec *standard_prose_range_normative_statements(const char *text);

/**
 * @brief Finds the word a statement names, in the diagram's own numbering.
 *
 * "the second header word" is the second word the diagram lists, whatever it
 * happens to call it, so a diagram numbering from zero is read correctly.
 *
 * @param statement      One numbered statement.
 * @param diagram_words  List of int: the word numbers the diagram shows.
 * @return The word number as an int value; NULL when the statement names no word or
 *         the diagram has too few.
 */

sp_val *standard_prose_range_ordinal_word(const char *statement, const sp_val *diagram_words);

/** @brief One rule's range, tied to one field the diagram already shows. */

struct standard_normative_range_link {
	const char *candidate_id;
	const char *target_cell_id;
	const char *target_label;
	const char *normalized_name;
	const char *quoted_name;
	const char *requirement_source_id;
	int64_t statement_index;
	const char *range_text;
	int64_t high_bit;
	int64_t low_bit;
	int64_t width;
	sp_val *word_index;           /**< Int, or NULL when the field has no word. */
	sp_val *ordinal_word_index;   /**< Int, or NULL when the rule names no word. */
	enum match_method match_method;
	enum link_status status;
	struct sp_strv *warnings;
	const char *link_fingerprint;
};

/**
 * @brief Creates an empty link.
 *
 * @return A zeroed link with no warnings and an empty fingerprint.
 */

struct standard_normative_range_link *standard_normative_range_link_new(void);

/**
 * @brief Whether a link may position its field.
 *
 * @param self  Link.
 * @return true when linked and free of warnings.
 */

bool standard_normative_range_link_usable(const struct standard_normative_range_link *self);

/**
 * @brief Serializes a link.
 *
 * @param self  Link.
 * @return A dict with one key per field, enums as their names, warnings as a list.
 */

sp_val *standard_normative_range_link_to_val(const struct standard_normative_range_link *self);

/** @brief A field the diagram shows but does not position. */

struct prose_field_target {
	const char *cell_id;
	const char *label;
	sp_val *word_index;           /**< Int, or NULL when the word is unknown. */
	struct sp_strv *source_ids;
	const char *provenance;
};

/**
 * @brief Creates an empty target.
 *
 * @return A zeroed target with an empty source list.
 */

struct prose_field_target *prose_field_target_new(void);

/**
 * @brief Finds every link the evidence supports, and every one it refuses, with reasons.
 *
 * A statement qualifies only when it is a requirement, cites canonical text,
 * carries exactly one range and exactly one quoted name, names a word, and
 * that name picks out exactly one unpositioned field of this diagram in the
 * same section. Anything less is returned as a refusal, never as a link.
 *
 * @param targets        Vector of struct prose_field_target *.
 * @param units          Vector of struct standard_document_unit *.
 * @param candidate_id   Identifier of the bitfield candidate the targets belong to.
 * @param sections       Sections the diagram cites; NULL or empty accepts any section.
 * @param diagram_words  List of int: the word numbers the diagram shows.
 * @param word_width     Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
 * @param refused        Receives a vector of struct standard_normative_range_link *, the
 *                       refusals; may be NULL when not wanted.
 * @return Vector of struct standard_normative_range_link *, the settled links ordered
 *         by target cell.
 */

struct sp_vec *standard_prose_range_normative_range_links(const struct sp_vec *targets,
		const struct sp_vec *units, const char *candidate_id,
		const struct sp_set *sections, const sp_val *diagram_words,
		int64_t word_width, struct sp_vec **refused);

/** @brief Raised when a reviewed link is malformed. Derives from RuntimeError. */

SP_EXC_DECLARE(ProseRangeError);

/**
 * @brief One person's decision about one link, and the facts they decided on.
 *
 * A link is evidence from outside the diagram, so an approval that permits it
 * says which link, positioning which field, from which requirement, at which
 * bits, in which word. Binding the fingerprint alone would let the facts
 * behind it move while the approval still looked current.
 */

struct standard_reviewed_link {
	const char *link_fingerprint;
	const char *target_cell_id;
	const char *normative_source_id;
	int64_t high_bit;
	int64_t low_bit;
	sp_val *word_index;           /**< Int, or NULL when the field has no word. */
	bool accepted;
	const char *role;             /**< "FIELD" or "RESERVED". */
};

/**
 * @brief Creates a reviewed link with the defaults: empty strings, no word, role "FIELD".
 *
 * Fill the fields, then call standard_reviewed_link_post_init().
 *
 * @return The reviewed link, not yet validated.
 */

struct standard_reviewed_link *standard_reviewed_link_new(void);

/**
 * @brief Validates a filled reviewed link.
 *
 * @param self  Reviewed link.
 * @return 0 when valid; -1 with a pending error otherwise.
 * @exception ProseRangeError when the fingerprint is not "lnk-" and 16 hex digits, the
 *            field or source is missing, the role is unknown or the range is inverted.
 */

int standard_reviewed_link_post_init(const struct standard_reviewed_link *self);

/**
 * @brief Gives exactly the facts the reviewer saw, in a form that can be compared.
 *
 * @param self  Reviewed link.
 * @return A list: fingerprint, target cell, source, high bit, low bit, word index.
 */

sp_val *standard_reviewed_link_bound(const struct standard_reviewed_link *self);

/**
 * @brief Records a decision about a link.
 *
 * @param link      Link that was reviewed.
 * @param accepted  The reviewer's decision.
 * @param role      "FIELD" or "RESERVED"; NULL for "FIELD".
 * @return The reviewed link; NULL with a pending error on failure.
 * @exception ProseRangeError when the link's facts do not make a valid reviewed link.
 */

struct standard_reviewed_link *standard_reviewed_link_of(
		const struct standard_normative_range_link *link, bool accepted,
		const char *role);

/**
 * @brief Whether a decision was taken on exactly the facts a link carries now.
 *
 * @param self  Reviewed link.
 * @param link  Link as it stands.
 * @return true when the bound facts are equal; false with a pending error on failure.
 * @exception ProseRangeError when the link's facts do not make a valid reviewed link.
 */

bool standard_reviewed_link_matches(const struct standard_reviewed_link *self,
		const struct standard_normative_range_link *link);

/**
 * @brief Serializes a reviewed link.
 *
 * @param self  Reviewed link.
 * @return A dict with one key per field.
 */

sp_val *standard_reviewed_link_to_val(const struct standard_reviewed_link *self);

/**
 * @brief Reads a reviewed link back from its serialized form.
 *
 * @param raw  Dict written by standard_reviewed_link_to_val(); "role" may be absent.
 * @return The reviewed link; NULL with a pending error on failure.
 * @exception ProseRangeError when a key is missing, a value has the wrong type or the
 *            link does not validate.
 */

struct standard_reviewed_link *standard_reviewed_link_from_val(const sp_val *raw);

#endif
