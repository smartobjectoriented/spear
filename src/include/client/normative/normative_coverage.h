/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class Applicability;
class Coverage;
class CoverageEntry;
class ProvisionRecord;
class Universe;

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

class CoverageEntry {
public:
	const ProvisionRecord *record;
	const char *origin;          /**< NORMATIVE_COVERAGE_CITED or _CLOSURE */
	const char *coverage_reason;
	const char *source_relation;
	const char *originating;     /**< the instance it was reached from */
	const char *parent;          /**< what the relation runs through */

	/**
	 * @brief Creates an entry with the defaults.
	 *
	 * @return An entry whose texts are ""; record and origin are left to the caller.
	 */

	static CoverageEntry *create();

	/**
	 * @brief Gives the identity of the entry's provision.
	 *
	 * @return normative_coverage_instance_of() of its record.
	 */

	const char *instance() const;
};

/**
 * @brief The coverage set of one change.
 */

class Coverage {
public:
	Strv *retrieved;     /**< instance ids the normative pass looked at */
	Vec *entries;        /**< CoverageEntry * */
	bool complete;
	const char *incomplete_reason;
	Strv *ungrouped;     /**< cited instances the store groups with nothing */

	/**
	 * @brief Creates an empty coverage set.
	 *
	 * @return A set without entries, not complete, with "" as its reason.
	 */

	static Coverage *create();

	/**
	 * @brief Selects the entries the normative pass cited.
	 *
	 * @return Vector of CoverageEntry * whose origin is NORMATIVE_COVERAGE_CITED.
	 */

	Vec *cited() const;

	/**
	 * @brief Selects the entries structural closure added.
	 *
	 * @return Vector of CoverageEntry * whose origin is NORMATIVE_COVERAGE_CLOSURE.
	 */

	Vec *added() const;
};

/**
 * @brief Gives the identity of a provision record.
 *
 * @param record  Provision record.
 * @return Its instance identity as text; its printed key when it has no
 *         instance identity.
 */

const char *normative_coverage_instance_of(const ProvisionRecord *record);

/**
 * @brief Tells whether a record is normative.
 *
 * @param record  Provision record.
 * @return True when its effective force is a permission, a recommendation or
 *         a requirement.
 */

bool normative_coverage_normative(const ProvisionRecord *record);

/**
 * @brief Every provision record of the bound revision, indexed by structure.
 */

class Universe {
public:
	Map *units;    /**< source id -> sp_val * (the unit, a dict) */
	Map *lists;    /**< (section, kind, heading path) -> Vec * of records */
	Map *tables;   /**< (section, table) -> Vec * of records */
	Map *by_key;   /**< printed key -> Vec * of records */
	Map *sections; /**< section -> Vec * of normative declarations */

	/**
	 * @brief Indexes the records of a revision.
	 *
	 * Only declarations enter the lists, the tables and the sections; every
	 * record is filed under its printed key.
	 *
	 * @param records  Vector of ProvisionRecord *.
	 * @param units    List of the units the records come from (dicts with
	 *                 "source_id", "heading_path" and "unit_position"); may be
	 *                 empty or NULL.
	 * @return The universe.
	 */

	static Universe *create(const Vec *records, const sp_val *units);

	/**
	 * @brief Finds the structural group a record is in.
	 *
	 * A numbered provision belongs to the list of its section, kind and immediate
	 * heading; a table row to its table.
	 *
	 * @param record   Provision record.
	 * @param parent   Receives a description of the group, "" when there is none.
	 * @param members  Receives the vector of ProvisionRecord * of the group,
	 *                 empty when there is none.
	 * @return NORMATIVE_COVERAGE_SAME_NORMATIVE_LIST or NORMATIVE_COVERAGE_SAME_TABLE;
	 *         NULL when the record is in no group.
	 */

	const char *group(const ProvisionRecord *record, const char **parent,
			  Vec **members) const;

	/**
	 * @brief Gives the normative declarations the store files under one section.
	 *
	 * @param section  Section number.
	 * @return Vector of ProvisionRecord *, empty when there is none.
	 */

	Vec *in_section(const char *section) const;

	/**
	 * @brief Finds the records a stated identity names.
	 *
	 * An instance identity ("key@digest") matches exactly; a printed key matches
	 * only when it names exactly one instance. Anything else names none.
	 *
	 * @param identity  Instance identity or printed key.
	 * @return Vector of ProvisionRecord *, possibly empty.
	 */

	Vec *resolve(const char *identity) const;

	/**
	 * @brief Gives the sort key of a record in document order.
	 *
	 * @param record  Provision record.
	 * @return List of the ordinal the document prints (0 when none), the position
	 *         of the record's unit and its source id, to compare with spv_cmp().
	 */

	sp_val *order(const ProvisionRecord *record) const;
};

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
 * @return Vector of ProvisionRecord *, each once, in order of discovery.
 */

Vec *normative_coverage_quoted(const char *answer, const Universe *universe);

/**
 * @brief Builds the coverage set: the cited provisions and their structural groups.
 *
 * Each cited provision brings the normative members of its list or table and,
 * one step and never onward, the declarations its text names outright. A
 * group or a closure over its limit is not absorbed and leaves the coverage
 * incomplete, as does an empty citation.
 *
 * @param cited      Vector of ProvisionRecord * the answer cites.
 * @param universe   Records of the bound revision.
 * @param retrieved  Instance ids the normative pass looked at; may be NULL.
 * @return The coverage set; NULL with a pending error on failure.
 */

Coverage *normative_coverage_close(const Vec *cited,
					  const Universe *universe,
					  const Strv *retrieved);

/**
 * @brief Whether a provision applies to a change, and on what basis.
 */

class Applicability {
public:
	const char *status;   /**< NORMATIVE_COVERAGE_APPLICABLE, _NOT_APPLICABLE or _UNRESOLVED */
	const char *basis;
	const char *advisory; /**< the model's view, recorded and never used */

	/**
	 * @brief Creates an applicability with the defaults.
	 *
	 * @return An applicability whose advisory is ""; status and basis are left to
	 *         the caller.
	 */

	static Applicability *create();
};

/**
 * @brief Tells how the user's request names a provision, if it does.
 *
 * @param objective  The request; NULL reads as empty.
 * @param record     Provision record.
 * @return "the request names ..." with the printed label or the section; ""
 *         when the request names neither.
 */

const char *normative_coverage_named_by(const char *objective,
					const ProvisionRecord *record);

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
 *                   it (Vec * of struct normative_coverage_statement *).
 * @param bound      Map from an instance id to the ids of the project checks
 *                   bound to it (Set *).
 * @return The applicability.
 */

Applicability *normative_coverage_decide(const CoverageEntry *entry,
						const char *objective,
						const Map *declared,
						const Map *bound);

#endif
