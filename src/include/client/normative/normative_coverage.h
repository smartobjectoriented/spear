/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which provisions a bound change answers to: cited, closed over structure,
 * scoped. Three sets, and every move between them recorded.
 *
 *   retrieved      what the normative pass looked at.
 *   cited          what its answer cites: the model's choice, and the start
 *                  of coverage, not the end of it.
 *   closed         the cited provisions, plus the provisions the document
 *                  itself groups them with: the other declarations of the
 *                  same numbered list, the other normative rows of the same
 *                  table, and provisions a cited one names outright. Only
 *                  relations the store represents, and bounded: a group past
 *                  the limit leaves coverage incomplete.
 *   applicability  each closed provision is APPLICABLE, NOT_APPLICABLE or
 *                  UNRESOLVED, and only a deterministic basis settles it: the
 *                  request names it, or the project declares it. That the
 *                  model cited it is advice, kept, and settles nothing.
 */

#ifndef NORMATIVE_NORMATIVE_COVERAGE_H
#define NORMATIVE_NORMATIVE_COVERAGE_H

#include <common/sp.h>

struct provision_record;

/**
 * @brief How a provision entered the coverage set.
 */

#define NORMATIVE_COVERAGE_CITED "CITED"
#define NORMATIVE_COVERAGE_CLOSURE "CLOSURE"

/**
 * @brief The structural relations closure follows.
 */

#define NORMATIVE_COVERAGE_SAME_NORMATIVE_LIST "SAME_NORMATIVE_LIST"
#define NORMATIVE_COVERAGE_SAME_TABLE "SAME_TABLE"
#define NORMATIVE_COVERAGE_EXPLICIT_REFERENCE "EXPLICIT_REFERENCE"

/**
 * @brief Applicability of a provision to a change.
 */

#define NORMATIVE_COVERAGE_APPLICABLE "APPLICABLE"
#define NORMATIVE_COVERAGE_NOT_APPLICABLE "NOT_APPLICABLE"
#define NORMATIVE_COVERAGE_UNRESOLVED "UNRESOLVED"

/**
 * @brief A structural group larger than this is not closed: coverage is incomplete.
 */

#define NORMATIVE_COVERAGE_GROUP_LIMIT 16

/**
 * @brief Nor is a closure that would add more than this in all.
 */

#define NORMATIVE_COVERAGE_CLOSURE_LIMIT 24

/**
 * @brief One provision in the coverage set, and how it got there.
 */

struct coverage_entry {
	const struct provision_record *record;
	const char *origin;          /**< NORMATIVE_COVERAGE_CITED or _CLOSURE */
	const char *coverage_reason;
	const char *source_relation;
	const char *originating;     /**< the instance it was reached from */
	const char *parent;          /**< what the relation runs through */
};

/**
 * @brief Creates an entry with the defaults.
 *
 * @return An entry whose texts are ""; record and origin are left to the caller.
 */

struct coverage_entry *coverage_entry_new(void);

/**
 * @brief Gives the identity of the entry's provision.
 *
 * @param self  Entry.
 * @return normative_coverage_instance_of() of its record.
 */

const char *coverage_entry_instance(const struct coverage_entry *self);

/**
 * @brief The coverage set of one change.
 */

struct coverage {
	struct sp_strv *retrieved;     /**< instance ids the normative pass looked at */
	struct sp_vec *entries;        /**< struct coverage_entry * */
	bool complete;
	const char *incomplete_reason;
	struct sp_strv *ungrouped;     /**< cited instances the store groups with nothing */
};

/**
 * @brief Creates an empty coverage set.
 *
 * @return A set without entries, not complete, with "" as its reason.
 */

struct coverage *coverage_new(void);

/**
 * @brief Selects the entries the normative pass cited.
 *
 * @param self  Coverage set.
 * @return Vector of struct coverage_entry * whose origin is NORMATIVE_COVERAGE_CITED.
 */

struct sp_vec *coverage_cited(const struct coverage *self);

/**
 * @brief Selects the entries structural closure added.
 *
 * @param self  Coverage set.
 * @return Vector of struct coverage_entry * whose origin is NORMATIVE_COVERAGE_CLOSURE.
 */

struct sp_vec *coverage_added(const struct coverage *self);

/**
 * @brief Gives the identity of a provision record.
 *
 * @param record  Provision record.
 * @return Its instance identity as text; its printed key when it has no
 *         instance identity.
 */

const char *normative_coverage_instance_of(const struct provision_record *record);

/**
 * @brief Tells whether a record is normative.
 *
 * @param record  Provision record.
 * @return True when its effective force is a permission, a recommendation or
 *         a requirement.
 */

bool normative_coverage_normative(const struct provision_record *record);

/**
 * @brief Every provision record of the bound revision, indexed by structure.
 */

struct universe {
	struct sp_map *units;    /**< source id -> sp_val * (the unit, a dict) */
	struct sp_map *lists;    /**< (section, kind, heading path) -> struct sp_vec * of records */
	struct sp_map *tables;   /**< (section, table) -> struct sp_vec * of records */
	struct sp_map *by_key;   /**< printed key -> struct sp_vec * of records */
	struct sp_map *sections; /**< section -> struct sp_vec * of normative declarations */
};

/**
 * @brief Indexes the records of a revision.
 *
 * Only declarations enter the lists, the tables and the sections; every
 * record is filed under its printed key.
 *
 * @param records  Vector of struct provision_record *.
 * @param units    List of the units the records come from (dicts with
 *                 "source_id", "heading_path" and "unit_position"); may be
 *                 empty or NULL.
 * @return The universe.
 */

struct universe *universe_new(const struct sp_vec *records, const sp_val *units);

/**
 * @brief Finds the structural group a record is in.
 *
 * A numbered provision belongs to the list of its section, kind and immediate
 * heading; a table row to its table.
 *
 * @param self     Universe.
 * @param record   Provision record.
 * @param parent   Receives a description of the group, "" when there is none.
 * @param members  Receives the vector of struct provision_record * of the group,
 *                 empty when there is none.
 * @return NORMATIVE_COVERAGE_SAME_NORMATIVE_LIST or NORMATIVE_COVERAGE_SAME_TABLE;
 *         NULL when the record is in no group.
 */

const char *universe_group(const struct universe *self, const struct provision_record *record,
			   const char **parent, struct sp_vec **members);

/**
 * @brief Gives the normative declarations the store files under one section.
 *
 * @param self     Universe.
 * @param section  Section number.
 * @return Vector of struct provision_record *, empty when there is none.
 */

struct sp_vec *universe_in_section(const struct universe *self, const char *section);

/**
 * @brief Finds the records a stated identity names.
 *
 * An instance identity ("key@digest") matches exactly; a printed key matches
 * only when it names exactly one instance. Anything else names none.
 *
 * @param self      Universe.
 * @param identity  Instance identity or printed key.
 * @return Vector of struct provision_record *, possibly empty.
 */

struct sp_vec *universe_resolve(const struct universe *self, const char *identity);

/**
 * @brief Gives the sort key of a record in document order.
 *
 * @param self    Universe.
 * @param record  Provision record.
 * @return List of the ordinal the document prints (0 when none), the position
 *         of the record's unit and its source id, to compare with spv_cmp().
 */

sp_val *universe_order(const struct universe *self, const struct provision_record *record);

/**
 * @brief Finds the provisions an answer cites by section and verbatim quotation.
 *
 * A provision without a printed label can only be cited as a section sign
 * followed by a quotation. The quote settles which body is meant when its
 * words, in order, are that body's own; each fragment of a quote shortened
 * with an ellipsis counts on its own, and short fragments identify nothing.
 *
 * @param answer    Answer of the normative pass.
 * @param universe  Records of the bound revision.
 * @return Vector of struct provision_record *, each once, in order of discovery.
 */

struct sp_vec *normative_coverage_quoted(const char *answer, const struct universe *universe);

/**
 * @brief Builds the coverage set: the cited provisions and their structural groups.
 *
 * Each cited provision brings the normative members of its list or table and,
 * one step and never onward, the declarations its text names outright. A
 * group or a closure over its limit is not absorbed and leaves the coverage
 * incomplete, as does an empty citation.
 *
 * @param cited      Vector of struct provision_record * the answer cites.
 * @param universe   Records of the bound revision.
 * @param retrieved  Instance ids the normative pass looked at; may be NULL.
 * @return The coverage set; NULL with a pending error on failure.
 */

struct coverage *normative_coverage_close(const struct sp_vec *cited,
					  const struct universe *universe,
					  const struct sp_strv *retrieved);

/**
 * @brief Whether a provision applies to a change, and on what basis.
 */

struct applicability {
	const char *status;   /**< NORMATIVE_COVERAGE_APPLICABLE, _NOT_APPLICABLE or _UNRESOLVED */
	const char *basis;
	const char *advisory; /**< the model's view, recorded and never used */
};

/**
 * @brief Creates an applicability with the defaults.
 *
 * @return An applicability whose advisory is ""; status and basis are left to
 *         the caller.
 */

struct applicability *applicability_new(void);

/**
 * @brief Tells how the user's request names a provision, if it does.
 *
 * @param objective  The request; NULL reads as empty.
 * @param record     Provision record.
 * @return "the request names ..." with the printed label or the section; ""
 *         when the request names neither.
 */

const char *normative_coverage_named_by(const char *objective,
					const struct provision_record *record);

/**
 * @brief One statement of the project about the applicability of a provision.
 */

struct normative_coverage_statement {
	const char *status;    /**< NORMATIVE_COVERAGE_APPLICABLE or _NOT_APPLICABLE */
	const char *reason;
	const char *authority;
};

/**
 * @brief Decides an entry's applicability, from deterministic facts only.
 *
 * In order: what the project declares (contradictory declarations resolve
 * nothing), a conformance check the project binds to the provision, then the
 * wording of the request. A citation by the normative pass is recorded as
 * advice and decides nothing.
 *
 * @param entry      Coverage entry.
 * @param objective  The user's request.
 * @param declared   Map from an instance id to the project's statements about
 *                   it (struct sp_vec * of struct normative_coverage_statement *).
 * @param bound      Map from an instance id to the ids of the project checks
 *                   bound to it (struct sp_set *).
 * @return The applicability.
 */

struct applicability *normative_coverage_decide(const struct coverage_entry *entry,
						const char *objective,
						const struct sp_map *declared,
						const struct sp_map *bound);

#endif
