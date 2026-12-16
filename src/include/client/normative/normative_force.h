/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a provision is allowed to establish, and what its words actually say.
 *
 * Three things are kept apart. The role is what the document prints (Rule,
 * Recommendation, Permission, Observation, Definition, or nothing): it is
 * structure, never words. The lexical modals are the modal verbs occurring in
 * the text; some of them belong to another provision this one talks about.
 * The effective force is what the provision may be used as evidence for.
 *
 * The role is a ceiling, not a floor: a Rule that says "should" supports a
 * recommendation, and an Observation that says "must" supports nothing
 * binding. What a role means belongs to the document: a standard declares its
 * own taxonomy, and the conventional reading is only the default.
 */

#ifndef NORMATIVE_NORMATIVE_FORCE_H
#define NORMATIVE_NORMATIVE_FORCE_H

#include <common/sp.h>

class ForceAssessment;
class Modal;
class RoleTaxonomy;

/**
 * @brief Forces, ordered so that "at most this strong" is a comparison.
 */

#define NORMATIVE_FORCE_INFORMATIVE_FORCE 0
#define NORMATIVE_FORCE_PERMISSION_FORCE 1
#define NORMATIVE_FORCE_RECOMMENDATION_FORCE 2
#define NORMATIVE_FORCE_REQUIREMENT_FORCE 3

/**
 * @brief Roles: the names a document prints. A taxonomy may add its own.
 */

#define NORMATIVE_FORCE_RULE "RULE"
#define NORMATIVE_FORCE_REQUIREMENT "REQUIREMENT"
#define NORMATIVE_FORCE_RECOMMENDATION "RECOMMENDATION"
#define NORMATIVE_FORCE_PERMISSION "PERMISSION"
#define NORMATIVE_FORCE_OBSERVATION "OBSERVATION"
#define NORMATIVE_FORCE_DEFINITION "DEFINITION"
#define NORMATIVE_FORCE_INFORMATIVE "INFORMATIVE"
#define NORMATIVE_FORCE_UNLABELLED "UNLABELLED"

/**
 * @brief Whether a modal occurrence is imposed by its provision or only reported.
 */

#define NORMATIVE_FORCE_ESTABLISHED "ESTABLISHED_MODALITY"
#define NORMATIVE_FORCE_REPORTED "REPORTED_MODALITY"

/**
 * @brief Names a force.
 *
 * @param force  One of the NORMATIVE_FORCE_*_FORCE values.
 * @return "informative", "permission", "recommendation" or "requirement"; NULL
 *         for any other value.
 */

const char *normative_force_force_name(int64_t force);

/**
 * @brief Maps a printed label onto a role.
 *
 * Spelling only: spaces, underscores, hyphens and case are ignored.
 *
 * @param kind  Label as the document prints it; NULL reads as empty.
 * @return The role, NORMATIVE_FORCE_UNLABELLED when the label names none.
 */

const char *normative_force_role_of(const char *kind);

/**
 * @brief What the roles of one document are entitled to establish.
 *
 * A ceiling per role. A role that is not named falls to default_ceiling,
 * deliberately the most permissive reading: silencing a role whose semantics
 * nobody declared would discard normative text.
 */

class RoleTaxonomy {
public:
	const char *name;
	sp_val *ceilings; /**< dict: role -> force (int) */
	int64_t default_ceiling;

	/**
	 * @brief Creates a taxonomy with the defaults.
	 *
	 * @return A taxonomy named "conventional", without ceilings, whose default
	 *         ceiling is NORMATIVE_FORCE_REQUIREMENT_FORCE.
	 */

	static RoleTaxonomy *create();

	/**
	 * @brief Builds a taxonomy from a stored profile.
	 *
	 * The profile holds "name", "ceilings" (printed role -> force) and
	 * "default_ceiling"; a force is a force name or its integer.
	 *
	 * @param data  Profile, a dict.
	 * @return The taxonomy; NULL with a pending error on failure.
	 * @exception ValueError when a force is a boolean.
	 * @exception KeyError when a force name is unknown.
	 * @exception AttributeError when data or its ceilings is not a dict.
	 */

	static RoleTaxonomy *from_mapping(const sp_val *data);

	/**
	 * @brief Gives the strongest force a provision of a role may establish.
	 *
	 * @param role  Role name.
	 * @return The role's ceiling, the default ceiling when the role is not named.
	 */

	int64_t ceiling(const char *role) const;

	/**
	 * @brief Tells whether a role may establish a force.
	 *
	 * @param role   Role name.
	 * @param force  Force to establish.
	 * @return True when force does not exceed the role's ceiling.
	 */

	bool may_establish(const char *role, int64_t force) const;
};

/**
 * @brief Gives the conventional reading of the roles.
 *
 * Rules and Requirements bind; a Recommendation recommends; a Permission
 * permits; an Observation, a Definition and informative prose describe.
 * Unlabelled body text is left at the top, because normative prose is often
 * unnumbered.
 *
 * @return The shared conventional taxonomy; not to be modified.
 */

RoleTaxonomy *normative_force_conventional(void);

/**
 * @brief Registers the taxonomy a standard declares for itself.
 *
 * @param standard_id  Standard, or "standard@revision".
 * @param taxonomy     Its taxonomy.
 * @return taxonomy.
 */

RoleTaxonomy *normative_force_register_taxonomy(const char *standard_id,
							 RoleTaxonomy *taxonomy);

/**
 * @brief Looks up the taxonomy declared for a standard.
 *
 * The revision's own registration wins over the standard's.
 *
 * @param standard_id  Standard; may be NULL.
 * @param revision     Revision; may be NULL.
 * @return The declared taxonomy, else the conventional one.
 */

RoleTaxonomy *normative_force_taxonomy_for(const char *standard_id,
						    const char *revision);

/**
 * @brief One modal occurrence, and whether its provision is imposing it.
 */

class Modal {
public:
	int64_t force;
	const char *word;
	const char *sentence;
	const char *status; /**< NORMATIVE_FORCE_ESTABLISHED or NORMATIVE_FORCE_REPORTED */
	const char *why;    /**< why it is reported; "" when established */

	/**
	 * @brief Creates an empty modal occurrence.
	 *
	 * @return A modal whose why is ""; the other fields are left to the caller.
	 */

	static Modal *create();

	/**
	 * @brief Tells whether the provision itself imposes this modal.
	 *
	 * @return True when its status is NORMATIVE_FORCE_ESTABLISHED.
	 */

	bool established() const;
};

/**
 * @brief Finds every modal occurrence in a text, with why it is or is not imposed.
 *
 * Read sentence by sentence: a provision may state a requirement in one
 * sentence and describe someone else's in the next. A modal is reported when
 * it sits inside a quotation, when another provision is the subject of the
 * statement, or when its clause attributes the statement to another text.
 *
 * @param text  Provision text; NULL reads as empty.
 * @return Vector of Modal *, in order of sentence, then force from the
 *         strongest, then position.
 */

Vec *normative_force_modals(const char *text);

/**
 * @brief What one provision may be used as evidence for, and why.
 */

class ForceAssessment {
public:
	const char *role;
	int64_t authority;           /**< the role's ceiling */
	Vec *lexical;      /**< Modal *: every occurrence, graded */
	Vec *established;  /**< Modal *: those the provision imposes */
	Vec *reported;     /**< Modal *: those it only reports */

	/**
	 * @brief Creates an empty assessment.
	 *
	 * @return An assessment with three empty vectors; role and authority are left
	 *         to the caller.
	 */

	static ForceAssessment *create();

	/**
	 * @brief Gives the strongest force the provision's own words impose.
	 *
	 * @return The strongest established force, informative when there is none.
	 */

	int64_t spoken() const;

	/**
	 * @brief Gives what the provision may support: its words, capped by its authority.
	 *
	 * @return The weaker of the authority and the spoken force.
	 */

	int64_t effective() const;

	/**
	 * @brief Explains the assessment in one line.
	 *
	 * @return The role's ceiling, the modal words found, the force supported and,
	 *         when there are any, the modals reported rather than imposed.
	 */

	char *explanation() const;
};

/**
 * @brief Assesses what a provision with this printed role and this text may support.
 *
 * A modal stronger than the role may impose is graded as reported, whatever
 * its sentence looks like.
 *
 * @param text      Provision text; NULL reads as empty.
 * @param role      Role; NULL or "" derives it from kind.
 * @param kind      Printed label, used when role is not given; may be NULL.
 * @param taxonomy  Taxonomy of the document; NULL takes the conventional one.
 * @return The assessment.
 */

ForceAssessment *normative_force_assess(const char *text, const char *role,
						const char *kind,
						const RoleTaxonomy *taxonomy);

#endif
