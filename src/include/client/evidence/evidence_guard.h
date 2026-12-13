/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a final answer may assert about a structure the evidence leaves open.
 *
 * The distinction a model keeps losing is not arithmetic but normative:
 *
 *     supported    bits 31..16 are unclaimed by the established fields
 *     unsupported  the label "Reserved" occupies bits 31..16
 *
 * The first follows from a stated word width and a stated range. The second
 * binds an unresolved normative label to a concrete range, which no evidence
 * establishes. So the boundary is enforced where it can be enforced
 * deterministically -- on the finished answer, after every tool call, out of
 * the model's sight -- rather than asked for again.
 */

#ifndef EVIDENCE_EVIDENCE_GUARD_H
#define EVIDENCE_EVIDENCE_GUARD_H

#include <common/sp.h>

/**
 * @brief Violation kind: the answer denies a fact the evidence states outright.
 */

#define EVIDENCE_GUARD_CONTRADICTS_ESTABLISHED_EVIDENCE "CONTRADICTS_ESTABLISHED_EVIDENCE"

/**
 * @brief Violation kind: a range a diagram prints inside one cell, used as a
 *        position in the enclosing word.
 */

#define EVIDENCE_GUARD_CELL_LOCAL_RANGE_USED_AS_GLOBAL "CELL_LOCAL_RANGE_USED_AS_GLOBAL"

/**
 * @brief Everything the session's tool results actually established.
 *
 * Every dict is keyed by the label with case, spacing and punctuation taken
 * off, and keeps the printed label in its entry.
 */

struct evidence_ledger {
	/**
	 * Positioned fields: key -> dict of "label", "msb", "lsb", "width",
	 * "word_index" and "source".
	 */

	sp_val *established;
	sp_val *unresolved;	/**< key -> label present with no position or width. */
	sp_val *word_widths;	/**< Word index, as text -> width in bits. */
	sp_val *structures;	/**< A list: definition ids read. */
	sp_val *sources;	/**< A list: source ids behind the facts. */
	bool incomplete;	/**< A structure declared itself structurally incomplete. */

	/**
	 * Facts a fetched requirement states outright, kept apart from the
	 * structure facts above: key -> dict of "label", "offset", "length"
	 * and "provenance" for octets, of "label", "word_index" and
	 * "provenance" for words.
	 */

	sp_val *octet_fields;
	sp_val *word_fields;

	/**
	 * Ranges a diagram prints inside one cell: key -> dict of "label",
	 * "msb", "lsb", "column" and "provenance". Not merged into
	 * `established`, which means a position in the enclosing word: a
	 * cell's range is local to the cell until something says how the cells
	 * compose.
	 */

	sp_val *cell_fields;
	sp_val *members;		/**< key -> label of a stated member of the record. */
	sp_val *record;			/**< "label", "octets", "words", "word_width" as stated. */
	struct sp_vec *fetch_facts;	/**< struct normative_fact *, in arrival order. */
};

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct evidence_ledger *evidence_ledger_new(void);

/**
 * @brief Reads one result of the structure tool. The payload is not modified.
 *
 * @param self     Ledger to extend.
 * @param payload  Parsed result; anything but a dict contributes nothing.
 * @return `self`; NULL with a pending error on failure.
 * @exception AttributeError, KeyError when an entry of the payload does not
 *            have the shape the structure tool gives.
 */

struct evidence_ledger *evidence_ledger_observe(struct evidence_ledger *self,
						const sp_val *payload);

/**
 * @brief Reads one result of the fetch tool. The payload is not modified.
 *
 * Only what the requirement says is stored. A length without an offset stays
 * a length: deriving the offset from the record's spare octets is arithmetic
 * about a hole, not an assignment.
 *
 * @param self     Ledger to extend.
 * @param payload  Parsed result.
 * @return `self`; NULL with a pending error on failure.
 */

struct evidence_ledger *evidence_ledger_observe_fetch(struct evidence_ledger *self,
						      const sp_val *payload);

/**
 * @brief Reads the diagram cells behind one fetched unit. Nothing is derived.
 *
 * @param self   Ledger to extend.
 * @param cells  The cells, struct cell * of standard/diagram_geometry; NULL
 *               for none.
 * @return `self`.
 */

struct evidence_ledger *evidence_ledger_observe_cells(struct evidence_ledger *self,
						      const struct sp_vec *cells);

/**
 * @brief Collects the octets the evidence actually places.
 *
 * @param self  Ledger to ask.
 * @return The octet indexes of every field with an offset and a length, each
 *         as decimal text.
 */

struct sp_set *evidence_ledger_positioned_octets(const struct evidence_ledger *self);

/**
 * @brief Tells whether the ledger holds any structural fact.
 *
 * @param self  Ledger to ask.
 * @return true when a field, a label, a record or a cell was observed.
 */

bool evidence_ledger_knows_anything(const struct evidence_ledger *self);

/**
 * @brief Finds the unsupported concrete structural claims in a finished answer.
 *
 * A label bound to a bit range, a width or an octet position is checked
 * against the ledger; a range described as a hole ("bits 31..16 remain
 * unclaimed") is an arithmetic observation and is left alone. A ledger that
 * knows nothing judges nothing.
 *
 * @param answer  Answer to read, markdown included; NULL reads as "".
 * @param ledger  What the evidence established.
 * @return A list of dicts, each a claim ("label", "kind", "detail", "span" as
 *         [start, end] in code points, and what its kind carries) with the
 *         "reason" it is refused. NULL with a pending error on failure.
 */

sp_val *evidence_guard_validate(const char *answer, const struct evidence_ledger *ledger);

/**
 * @brief Lists the members with no stated offset whose position the constraints force.
 *
 * @param ledger  What the evidence established.
 * @return A dict: key -> [low, high], the only octet interval the member's
 *         stated length can occupy. NULL with a pending error on failure.
 */

sp_val *evidence_guard_entailed_octets(const struct evidence_ledger *ledger);

/**
 * @brief Writes a grounded partial answer: what is established, what is not, and why.
 *
 * @param ledger      What the evidence established.
 * @param violations  What evidence_guard_validate() found; not read.
 * @return The rendering, several lines without a final newline; NULL with a
 *         pending error on failure.
 */

char *evidence_guard_safe_rendering(const struct evidence_ledger *ledger,
				    const sp_val *violations);

/**
 * @brief Tells which path allowed or refused every octet placement in the answer.
 *
 * Three outcomes: the evidence states the position; it does not, but the
 * established constraints leave exactly one interval the claim could occupy;
 * or neither, and the claim is rejected.
 *
 * @param answer  Answer to read; NULL reads as "".
 * @param ledger  What the evidence established.
 * @return A list of dicts: "label", "detail", "path", "reason" and "proof"
 *         (None unless the placement was entailed). NULL with a pending
 *         error on failure.
 */

sp_val *evidence_guard_explain(const char *answer, const struct evidence_ledger *ledger);

/**
 * @brief What evidence_guard_guard() decided.
 */

struct evidence_guard_guard_result {
	const char *answer;	/**< The answer to show; the caller's own when !replaced. */
	sp_val *violations;	/**< As evidence_guard_validate(). */
	bool replaced;		/**< The answer was replaced by the grounded rendering. */
};

/**
 * @brief Gives the answer, or a grounded replacement, plus what was found.
 *
 * @param answer  Answer to guard; handed back untouched, NULL included, when
 *                nothing is found.
 * @param ledger  What the evidence established.
 * @return The decision; NULL with a pending error on failure.
 */

struct evidence_guard_guard_result *evidence_guard_guard(const char *answer,
							 const struct evidence_ledger *ledger);

#endif
