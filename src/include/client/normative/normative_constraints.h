/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a bound standard asks of a change, carried to the coding core and
 * checked against what it delivered.
 *
 * A mixed turn, a change that has to satisfy a standard, is not one loop
 * doing two jobs. The normative runtime finds the provisions; this module
 * turns what they say into a small packet the coding core can work from, and
 * later judges the final source against the same packet:
 *
 *   build             the constraints, one per provision the normative pass
 *                     cited, each taken from the provision's own text: its
 *                     force, the condition it is stated under, and the
 *                     counts, values and identifiers it names, verbatim.
 *                     Nothing is inferred; a provision the store could not
 *                     settle is carried as unresolved, never strengthened.
 *   brief             the packet as the coding core reads it.
 *   verifier_messages the final source and the packet, for a tool-less check.
 *   read_candidates   that check's answer, as candidate findings: the source
 *                     facts it quotes that the final tree holds, and its
 *                     reading of them, kept apart.
 *   adjudicate        each constraint's authoritative status: SATISFIED or
 *                     VIOLATED only on decisive evidence from the final
 *                     source; otherwise NOT_DEMONSTRATED.
 *   normative_status  the packet's verdict from its required constraints.
 *   composite         that verdict beside the implementation evidence.
 *   qualify           the answer, with every compliance claim the verdict
 *                     does not support marked where it stands.
 */

#ifndef NORMATIVE_NORMATIVE_CONSTRAINTS_H
#define NORMATIVE_NORMATIVE_CONSTRAINTS_H

#include <common/sp.h>

struct provision_record;
struct coverage;
struct normative_evidence_evidence;

/**
 * @brief The status of a constraint, and of a packet.
 */

#define NORMATIVE_CONSTRAINTS_SATISFIED "SATISFIED"
#define NORMATIVE_CONSTRAINTS_VIOLATED "VIOLATED"
#define NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED "NOT_DEMONSTRATED"
#define NORMATIVE_CONSTRAINTS_NOT_APPLICABLE "NOT_APPLICABLE"
#define NORMATIVE_CONSTRAINTS_AMBIGUOUS "AMBIGUOUS"
#define NORMATIVE_CONSTRAINTS_EVIDENCE_CONFLICT "EVIDENCE_CONFLICT"

/**
 * @brief What the model check may say about a constraint.
 *
 * A candidate is a lead, not a status: it is kept for the audit trail and
 * decides nothing.
 */

#define NORMATIVE_CONSTRAINTS_POSSIBLE_SATISFACTION "POSSIBLE_SATISFACTION"
#define NORMATIVE_CONSTRAINTS_POSSIBLE_VIOLATION "POSSIBLE_VIOLATION"
#define NORMATIVE_CONSTRAINTS_POSSIBLE_NOT_APPLICABLE "POSSIBLE_NOT_APPLICABLE"
#define NORMATIVE_CONSTRAINTS_POSSIBLE_AMBIGUITY "POSSIBLE_AMBIGUITY"
#define NORMATIVE_CONSTRAINTS_NO_FINDING "NO_FINDING"

/**
 * @brief How many constraints a packet carries unless the caller says otherwise.
 */

#define NORMATIVE_CONSTRAINTS_CARRY_LIMIT 12

/**
 * @brief System prompt of the tool-less check of the final source against a packet.
 */

extern const char *const normative_constraints_verifier_system;

/**
 * @brief System prompt of the second, advisory reading of one possible violation.
 */

extern const char *const normative_constraints_confirm_system;

/**
 * @brief Lists every status.
 *
 * @return The six NORMATIVE_CONSTRAINTS_* statuses, in declaration order.
 */

const struct sp_strv *normative_constraints_statuses(void);

/**
 * @brief One provision, as a change has to honour it.
 */

struct constraint {
	const char *constraint_id;
	const char *provision;         /**< the printed key, e.g. "Rule 8.4.1.1-2" */
	const char *instance_id;       /**< the provision's unique identity in the store */
	const char *source_id;
	sp_val *page;                  /**< int, NULL when unknown */
	const char *modality;          /**< "SHALL", "SHOULD" or "MAY" */
	const char *requirement;       /**< the provision's own words, capped */
	const char *condition;         /**< the clause it is stated under, verbatim */
	struct sp_strv *cardinality;
	struct sp_strv *values;
	struct sp_strv *identifiers;
	bool resolved;
	const char *unresolved_reason;
	const char *origin;            /**< "CITED" or "CLOSURE" */
	const char *coverage_reason;
	const char *source_relation;
	const char *originating;
	const char *applicability;
	const char *applicability_basis;
	const char *applicability_advisory;
};

/**
 * @brief Creates a constraint with the defaults.
 *
 * @return A resolved constraint of origin "CITED" and applicability
 *         "UNRESOLVED", with empty lists and "" for its other optional texts;
 *         the fields from constraint_id to requirement are left to the caller.
 */

struct constraint *constraint_new(void);

/**
 * @brief Says what the modality, condition and count mean for an implementation.
 *
 * @param self  Constraint.
 * @return The sentence the coding core reads; NULL with a pending error on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

char *constraint_implication(const struct constraint *self);

/**
 * @brief Renders a constraint as a dict.
 *
 * @param self  Constraint.
 * @return Dict with "id" for the constraint id, the other fields under their
 *         own names and "implication"; NULL with a pending error on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

sp_val *constraint_to_val(const struct constraint *self);

/**
 * @brief The packet: the constraints a change answers to, and how complete they are.
 */

struct normative_constraint_set {
	const char *set_id;
	const char *standard_id;
	const char *revision;
	const char *objective;
	struct sp_vec *constraints; /**< struct constraint * */
	bool coverage_complete;
	const char *coverage_reason;
	int64_t retrieved;
};

/**
 * @brief Creates a packet with the defaults.
 *
 * @return A packet without constraints, of incomplete coverage, with "" as
 *         coverage reason and 0 retrieved; the identifying fields are left to
 *         the caller.
 */

struct normative_constraint_set *normative_constraint_set_new(void);

/**
 * @brief Finds a constraint of the packet.
 *
 * @param self           Packet.
 * @param constraint_id  Constraint id, e.g. "C1".
 * @return The constraint, NULL when the packet has none with this id.
 */

struct constraint *normative_constraint_set_get(const struct normative_constraint_set *self,
						const char *constraint_id);

/**
 * @brief Renders a packet as a dict.
 *
 * @param self  Packet.
 * @return Dict of its fields, the constraints as a list of dicts; NULL with a
 *         pending error on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

sp_val *normative_constraint_set_to_val(const struct normative_constraint_set *self);

/**
 * @brief Builds the constraint a provision record states.
 *
 * The force comes from the record, never from prose. A record that needs
 * review, or that the store could not establish as a declaration, is carried
 * as unresolved.
 *
 * @param record         Provision record.
 * @param constraint_id  Id to give the constraint.
 * @return The constraint; NULL, without error, for an informative provision
 *         or one without text.
 */

struct constraint *normative_constraints_constraint_from(const struct provision_record *record,
							 const char *constraint_id);

/**
 * @brief Selects the records the normative pass's answer cites, in document order.
 *
 * Cited by printed label ("Rule 8.4.1.1-2") or by the source id the
 * citations name ("source std-650fe01d..."). Only those: an answer that cites
 * nothing identifiable cites nothing, and never the provisions retrieval
 * happened to return.
 *
 * @param records  Map from a printed key to its struct provision_record *.
 * @param answer   Answer of the normative pass.
 * @return Vector of struct provision_record *.
 */

struct sp_vec *normative_constraints_cited(const struct sp_map *records, const char *answer);

/**
 * @brief Builds the packet of the cited provisions alone, without structural closure.
 *
 * The coverage is what the answer happened to cite, and says so.
 *
 * @param records      Map from a printed key to its struct provision_record *.
 * @param answer       Answer of the normative pass.
 * @param standard_id  Bound standard.
 * @param revision     Bound revision.
 * @param objective    The change being asked for.
 * @param limit        Most constraints to carry; NORMATIVE_CONSTRAINTS_CARRY_LIMIT
 *                     by default.
 * @return The packet; NULL with a pending error on failure.
 */

struct normative_constraint_set *normative_constraints_build(const struct sp_map *records,
							     const char *answer,
							     const char *standard_id,
							     const char *revision,
							     const char *objective, int64_t limit);

/**
 * @brief Builds the packet from a coverage set.
 *
 * Every normative provision of the coverage set that is not established as
 * inapplicable, with how it came to be there and whether it applies. More
 * active provisions than the limit leave the coverage incomplete.
 *
 * @param coverage     Coverage set.
 * @param decisions    Map from an instance id to its struct applicability *;
 *                     an instance not given is unresolved. May be NULL.
 * @param standard_id  Bound standard.
 * @param revision     Bound revision.
 * @param objective    The change being asked for.
 * @param limit        Most constraints to carry; NORMATIVE_CONSTRAINTS_CARRY_LIMIT
 *                     by default.
 * @return The packet; NULL with a pending error on failure.
 */

struct normative_constraint_set *normative_constraints_from_coverage(
	const struct coverage *coverage, const struct sp_map *decisions, const char *standard_id,
	const char *revision, const char *objective, int64_t limit);

/**
 * @brief Writes the coding core's request: the objective and the constraints, compactly.
 *
 * @param packet  Packet.
 * @return The request text; NULL with a pending error on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

char *normative_constraints_brief(const struct normative_constraint_set *packet);

/**
 * @brief Numbers the lines of a text.
 *
 * @param text  Source text.
 * @return Each line prefixed by its number, right-aligned on five columns, and "| ".
 */

char *normative_constraints_numbered(const char *text);

/**
 * @brief Builds the check's request: the packet and the final text of the given files.
 *
 * The files are shown numbered, in order, within a fixed budget of characters.
 *
 * @param packet  Packet.
 * @param files   Final text of the source files (path -> const char *).
 * @return List of a system and a user message dict; NULL with a pending error
 *         on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

sp_val *normative_constraints_verifier_messages(const struct normative_constraint_set *packet,
						const struct sp_map *files);

/**
 * @brief Lists what the check must answer for a constraint, from its own fields.
 *
 * The questions name each part of what the provision states (that it is
 * optional, its condition, each count, each value) so none of it is read past.
 *
 * @param item  Constraint.
 * @return The questions.
 */

struct sp_strv *normative_constraints_questions(const struct constraint *item);

/**
 * @brief Builds the request for a second reading of one possible violation.
 *
 * Advisory only: the same model asked twice is not independent.
 *
 * @param constraint  Constraint said to be violated.
 * @param claim       The first check's reading, with the facts it quoted.
 * @param files       Final text of the source files (path -> const char *).
 * @return List of a system and a user message dict; NULL with a pending error
 *         on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

sp_val *normative_constraints_confirmation_messages(const struct constraint *constraint,
						    const char *claim,
						    const struct sp_map *files);

/**
 * @brief What the check said about one constraint.
 *
 * The source facts it quoted that the final tree holds, and its reading of
 * them, kept apart.
 */

struct candidate_finding {
	const char *constraint_id;
	const char *candidate;      /**< a NORMATIVE_CONSTRAINTS_POSSIBLE_* value or _NO_FINDING */
	const char *interpretation;
	struct sp_vec *facts;       /**< struct source_fact *, grounded only */
	int64_t ungrounded;         /**< quotes the final source does not hold */
	const char *advisory;       /**< a second reading's word, for the record only */
};

/**
 * @brief Creates a candidate finding with the defaults.
 *
 * @return A finding of NORMATIVE_CONSTRAINTS_NO_FINDING, without facts, with ""
 *         for its texts; constraint_id is left to the caller.
 */

struct candidate_finding *candidate_finding_new(void);

/**
 * @brief Renders a candidate finding as a dict.
 *
 * @param self  Candidate finding.
 * @return Dict with "candidate", "interpretation", "facts" (list of dicts),
 *         "ungrounded" and "advisory".
 */

sp_val *candidate_finding_to_val(const struct candidate_finding *self);

/**
 * @brief A constraint's authoritative status, and what it rests on.
 */

struct constraint_status {
	const char *constraint_id;
	const char *status;
	const char *reason;
	sp_val *evidence;      /**< list of [path, line, excerpt] lists */
	const char *authority; /**< "predicate:<TYPE>+check:<id>", "packet" or "none" */
	struct candidate_finding *candidate;           /**< may be NULL */
	struct normative_evidence_evidence *predicate; /**< the predicate's evidence; may be NULL */
};

/**
 * @brief Creates a constraint status with the defaults.
 *
 * @return A status with "" as reason, an empty evidence list and "none" as
 *         authority; constraint_id and status are left to the caller.
 */

struct constraint_status *constraint_status_new(void);

/**
 * @brief Reads the JSON object a model's answer holds.
 *
 * @param text  Answer; may be NULL.
 * @return The object between the first "{" and the last "}"; an empty dict
 *         when there is none or it does not parse.
 */

sp_val *normative_constraints_json_of(const char *text);

/**
 * @brief Reads the check's answer as candidate findings.
 *
 * Its quotes are held to the final source: a quote the final tree does not
 * hold, within a few lines of where it says, is counted and is not a fact.
 *
 * @param packet  Packet.
 * @param answer  The check's answer.
 * @param files   Final text of the source files (path -> const char *).
 * @return Map from a constraint id to its struct candidate_finding *, one per
 *         constraint of the packet; NULL with a pending error on failure.
 */

struct sp_map *normative_constraints_read_candidates(const struct normative_constraint_set *packet,
						     const char *answer,
						     const struct sp_map *files);

/**
 * @brief Decides each constraint's authoritative status.
 *
 * SATISFIED and VIOLATED come only from decisive evidence of an authoritative
 * provider on the final source epoch: a deterministic predicate, or a project
 * check bound to the provision. Decisive evidence that disagrees is an
 * EVIDENCE_CONFLICT, never whichever ran last. The check's findings are
 * candidates and decide nothing; an unresolved provision is AMBIGUOUS.
 *
 * @param packet      Packet.
 * @param candidates  Map from a constraint id to its struct candidate_finding *.
 * @param files       Final text of the source files (path -> const char *).
 * @param evidence    Vector of struct normative_evidence_evidence * the
 *                    providers returned; NULL consults the source predicates
 *                    alone.
 * @param epoch       Final source epoch; NULL reads as "".
 * @return Vector of struct constraint_status *, one per constraint of the
 *         packet; NULL with a pending error on failure.
 */

struct sp_vec *normative_constraints_adjudicate(const struct normative_constraint_set *packet,
						const struct sp_map *candidates,
						const struct sp_map *files,
						const struct sp_vec *evidence, const char *epoch);

/**
 * @brief Selects the violations a repair may act on.
 *
 * An applicable requirement, violated on decisive evidence. A model's finding
 * never enters the coding core as a fact, and neither does a requirement
 * whose applicability is unresolved.
 *
 * @param packet    Packet.
 * @param statuses  Vector of struct constraint_status *.
 * @return Vector of the struct constraint_status * that qualify.
 */

struct sp_vec *normative_constraints_repairable(const struct normative_constraint_set *packet,
						const struct sp_vec *statuses);

/**
 * @brief Gives the packet's verdict from its required constraints.
 *
 * SATISFIED only when the coverage is complete and every applicable
 * requirement is established to hold. A requirement whose applicability is
 * unresolved holds the verdict at NOT_DEMONSTRATED. MAY and SHOULD
 * constraints neither hold the verdict back nor make it.
 *
 * @param packet    Packet.
 * @param statuses  Vector of struct constraint_status *.
 * @return One of the NORMATIVE_CONSTRAINTS_* statuses.
 */

const char *normative_constraints_normative_status(const struct normative_constraint_set *packet,
						   const struct sp_vec *statuses);

/**
 * @brief Counts what is behind the verdict.
 *
 * @param packet    Packet.
 * @param statuses  Vector of struct constraint_status *.
 * @param excluded  Provisions left out as not applicable; 0 by default.
 * @return Dict with "coverage", "coverage_reason", "cited", "closure_added",
 *         "not_applicable_excluded", "required", "required_applicable",
 *         "satisfied", "violated", "not_demonstrated", "ambiguous",
 *         "conflicts" and "unresolved_applicability".
 */

sp_val *normative_constraints_coverage_report(const struct normative_constraint_set *packet,
					      const struct sp_vec *statuses, int64_t excluded);

/**
 * @brief Gives the user-facing status of a mixed turn: two dimensions, not one boolean.
 *
 * @param implementation  Implementation verdict, e.g. "VERIFIED" or "NO_CHANGE".
 * @param normative       Normative verdict of the packet.
 * @return The composite status line.
 */

const char *normative_constraints_composite(const char *implementation, const char *normative);

/**
 * @brief Marks every unhedged compliance claim the normative verdict does not support.
 *
 * @param answer     Answer text.
 * @param normative  Normative verdict of the packet.
 * @return answer itself when the verdict is SATISFIED; else the answer with
 *         " *(compliance not established)*" after each such claim.
 */

const char *normative_constraints_qualify(const char *answer, const char *normative);

/**
 * @brief Fingerprints the delivered source as it stands.
 *
 * Tracked changes and untracked files, as git reports them. What a build or a
 * check writes into its own output areas is not source and is left out.
 *
 * @param root  Root of the working tree.
 * @return Hex SHA-256 digest; "" when git cannot be run.
 */

char *normative_constraints_source_fingerprint(const char *root);

#endif
