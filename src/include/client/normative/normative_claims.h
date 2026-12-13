/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a normative answer claims, checked against what the evidence says.
 *
 * Retrieval is not agreement: an answer can cite the right clause and still
 * contradict it. This module keeps the evidence as more than section numbers
 * (the modality, content type and text of every unit the normative tools
 * returned) and checks the answer against it:
 *
 *   identifiers   a technical identifier the answer introduces must occur in
 *                 the evidence
 *   modality      a conclusion may not be stronger than the evidence it rests
 *                 on: informative < may < should < shall
 *   coherence     the principal conclusion may not contradict the evidence,
 *                 and an answer may not contradict itself
 *   cardinality   a maximum, minimum or exact count needs a clause that
 *                 states one; counting flags is not a clause
 *
 * plus ambiguous citations, a force credited to a provision whose role cannot
 * carry it, and a field placed where no retrieved description puts it.
 * Nothing here names a standard, a section, a field or a packet.
 */

#ifndef NORMATIVE_NORMATIVE_CLAIMS_H
#define NORMATIVE_NORMATIVE_CLAIMS_H

#include <common/sp.h>

struct provision_ledger;

/**
 * @brief The kinds of finding, as the "kind" of a finding dict.
 */

#define NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER "UNGROUNDED_IDENTIFIER"
#define NORMATIVE_CLAIMS_STRENGTHENED_MODALITY "STRENGTHENED_MODALITY"
#define NORMATIVE_CLAIMS_INCOHERENT_CONCLUSION "INCOHERENT_CONCLUSION"
#define NORMATIVE_CLAIMS_UNSUPPORTED_CARDINALITY "UNSUPPORTED_CARDINALITY"
#define NORMATIVE_CLAIMS_AMBIGUOUS_CITATION "AMBIGUOUS_CITATION"
#define NORMATIVE_CLAIMS_MISATTRIBUTED_FORCE "MISATTRIBUTED_FORCE"
#define NORMATIVE_CLAIMS_MISPOSITIONED_FIELD "MISPOSITIONED_FIELD"

/**
 * @brief Where a name that is not the document's own came from.
 *
 * The operator's request (the context selection's user-request source type)
 * or the repository the turn read. Either may say which implementation
 * entity is meant; neither is evidence.
 */

#define NORMATIVE_CLAIMS_REFERENT_FROM_REQUEST "USER_REQUEST"
#define NORMATIVE_CLAIMS_REFERENT_FROM_CODE "CODE_READ"

/**
 * @brief Levels: informative < permission < recommendation < requirement.
 *
 * A conclusion may sit at or below the level of its evidence, never above it.
 */

#define NORMATIVE_CLAIMS_INFORMATIVE 0
#define NORMATIVE_CLAIMS_PERMISSION 1
#define NORMATIVE_CLAIMS_RECOMMENDATION 2
#define NORMATIVE_CLAIMS_REQUIREMENT 3

/**
 * @brief Finds every match of the identifier pattern in a text.
 *
 * The pattern is the shape of a field, flag or symbol rather than of English:
 * an internal capital after a lower-case letter (AckV, ReqX), or capitalised
 * parts joined by a hyphen or an underscore (Req-V). Nothing is filtered or
 * deduplicated here; normative_claims_identifiers_in() does both.
 *
 * @param text  Text to scan; NULL reads as empty.
 * @return The matches, in order of occurrence.
 */

struct sp_strv *normative_claims_identifier_findall(const char *text);

/**
 * @brief Gives the upper-case tokens that have the identifier shape and are not field names.
 *
 * Acronyms every technical document uses about itself, binary size units,
 * and the standards bodies named by the SPEAR_STANDARD_BODIES environment
 * variable (comma or space separated), read once.
 *
 * @return The set, in upper case.
 */

const struct sp_set *normative_claims_not_identifiers(void);

/**
 * @brief Gives one spelling for comparison: Req-V, ReqV and req_v are one name.
 *
 * @param token  Identifier as written.
 * @return The token in lower case, without hyphens, underscores or whitespace.
 */

char *normative_claims_normalise(const char *token);

/**
 * @brief Lists the technical identifiers a text uses, as it spells them.
 *
 * The one place the shape of an identifier is decided, for the evidence
 * ledger and for the record of what a turn read out of a repository.
 *
 * @param text  Text to scan; NULL reads as empty.
 * @return First occurrences in order, less the tokens that are not identifiers.
 */

struct sp_strv *normative_claims_identifiers_in(const char *text);

/**
 * @brief One unit the normative tools returned, with its words.
 */

struct evidence_unit {
	const char *section;
	const char *source_id;
	const char *modality; /**< as stored: SHALL, MUST, SHOULD, MAY or NONE */
	const char *content_type;
	const char *text;
};

/**
 * @brief Creates a unit with the defaults.
 *
 * @return A unit whose modality is "NONE" and whose other fields are "".
 */

struct evidence_unit *evidence_unit_new(void);

/**
 * @brief Gives what a unit is entitled to establish.
 *
 * The stronger of the stored modality and of the modal words of the text:
 * where the store disagrees with the words, the words win, because the words
 * are the document and the stored type is an extraction artefact.
 *
 * @param self  Unit.
 * @return One of the NORMATIVE_CLAIMS_* levels.
 */

int64_t evidence_unit_level(const struct evidence_unit *self);

/**
 * @brief Every unit the normative tools returned this turn, with its words.
 *
 * The provision ledger holds the same retrievals at provision granularity. A
 * unit is the container: one of them may carry a Permission, an Observation
 * and a Rule sharing an ordinal, and a claim about one of those is not
 * grounded by the others.
 */

struct normative_evidence {
	struct sp_vec *units;                /**< struct evidence_unit * */
	struct provision_ledger *provisions; /**< the retrievals, provision by provision */
};

/**
 * @brief Creates an empty evidence record.
 *
 * @return Evidence without units, over a new provision ledger.
 */

struct normative_evidence *normative_evidence_new(void);

/**
 * @brief Collects the units and provisions of one tool result.
 *
 * Every dict of the payload, at any depth, whose "text" or "snippet" is a
 * non-blank string is a unit. The payload is not modified.
 *
 * @param self     Evidence to extend.
 * @param payload  Decoded tool result.
 * @return self; NULL with a pending error when the provision ledger fails.
 */

struct normative_evidence *normative_evidence_observe(struct normative_evidence *self,
						      const sp_val *payload);

/**
 * @brief Gives the text of every unit, one per line.
 *
 * @param self  Evidence.
 * @return The unit texts joined by newlines.
 */

char *normative_evidence_text(const struct normative_evidence *self);

/**
 * @brief Tells whether anything was retrieved.
 *
 * @param self  Evidence.
 * @return True when there is at least one unit.
 */

bool normative_evidence_knows_anything(const struct normative_evidence *self);

/**
 * @brief Gives the strongest thing the retrieved evidence establishes.
 *
 * @param self  Evidence.
 * @return The highest unit level, informative when there is no unit.
 */

int64_t normative_evidence_level(const struct normative_evidence *self);

/**
 * @brief Collects every technical identifier the evidence itself uses, normalised.
 *
 * Normalised because a document spells one field two ways (Req-V in a
 * heading, ReqV in a table row) and an answer may pick either.
 *
 * @param self  Evidence.
 * @return The normalised identifiers.
 */

struct sp_set *normative_evidence_identifiers(const struct normative_evidence *self);

/**
 * @brief Lists the identifiers the evidence uses, as it spells them.
 *
 * For telling a writer which spelling the document actually uses.
 *
 * @param self  Evidence.
 * @return The distinct spellings, sorted.
 */

struct sp_strv *normative_evidence_identifier_forms(const struct normative_evidence *self);

/**
 * @brief Selects the units that restrict rather than permit.
 *
 * @param self  Evidence.
 * @return Vector of struct evidence_unit * whose text prohibits or bounds a quantity.
 */

struct sp_vec *normative_evidence_restrictive_units(const struct normative_evidence *self);

/**
 * @brief Tells whether a retrieved unit states a bound.
 *
 * @param self  Evidence.
 * @return True when the text of some unit states a maximum, a minimum or an exact count.
 */

bool normative_evidence_states_a_bound(const struct normative_evidence *self);

/**
 * @brief Resolves the provisions an answer cites.
 *
 * Asked of the provision ledger: substring matching against unit text cannot
 * tell a Rule from a Recommendation sharing a label and often a unit.
 *
 * @param self       Evidence.
 * @param answer     Answer text; NULL reads as empty.
 * @param resolved   Receives the keys of the cited provisions, as the ledger
 *                   gives them.
 * @param ambiguous  Receives the citations that name more than one provision,
 *                   as the ledger reports them.
 * @return 0; -1 with a pending error when the ledger fails.
 */

int normative_evidence_cited_provisions(const struct normative_evidence *self,
					const char *answer, struct sp_vec **resolved,
					struct sp_vec **ambiguous);

/**
 * @brief Gives the provision records an answer points at, as evidence.
 *
 * A record is returned only when the printed label names exactly one
 * declaration: nothing is grounded by guessing which instance was meant.
 *
 * @param self    Evidence.
 * @param answer  Answer text; NULL reads as empty.
 * @return Vector of struct provision_record *; NULL with a pending error on failure.
 */

struct sp_vec *normative_evidence_cited_units(const struct normative_evidence *self,
					      const char *answer);

/**
 * @brief Gives the exact provision instances an answer rests on.
 *
 * Carried through rather than derived again from the rendered citation: a
 * printed label may name several declarations.
 *
 * @param self    Evidence.
 * @param answer  Answer text; NULL reads as empty.
 * @return Vector of struct provision_instance_id *, one per cited record; NULL
 *         with a pending error on failure.
 */

struct sp_vec *normative_evidence_cited_instances(const struct normative_evidence *self,
						  const char *answer);

/**
 * @brief Gives the level of the units that carry the given citations.
 *
 * A citation with a kind ("Rule 8.3.1.5-2") must match kind and number,
 * whatever the spacing and case; a bare number matches any unit carrying it.
 *
 * @param self       Evidence.
 * @param citations  Citations as written.
 * @return The highest level among the matching units; the level of all the
 *         evidence when no unit matches.
 */

int64_t normative_evidence_level_for(const struct normative_evidence *self,
				     const struct sp_strv *citations);

/**
 * @brief Collects the values the retrieved clauses actually bound things to.
 *
 * "only one bit out of three" states a bound of one; the three is the size of
 * the set being chosen from.
 *
 * @param self  Evidence.
 * @return The values in lower case, as digits or as number words.
 */

struct sp_set *normative_evidence_bound_values(const struct normative_evidence *self);

/**
 * @brief Tells whether a clause states a bound and names this value.
 *
 * @param self   Evidence.
 * @param value  Value as digits or as a number word from one to ten.
 * @return True when a retrieved clause bounds something to this value, in
 *         either spelling.
 */

bool normative_evidence_states_bound_of(const struct normative_evidence *self,
					const char *value);

/**
 * @brief Extracts the opening claim of an answer, as prose.
 *
 * The first sentence of the first line that is neither blank nor a preface
 * added by the guards, without its leading markup.
 *
 * @param answer  Answer text; NULL reads as empty.
 * @return The sentence, "" when the answer has none.
 */

char *normative_claims_principal(const char *answer);

/**
 * @brief Reads what a sentence asserts.
 *
 * Two readings, and the stronger one is the claim: the sentence's own modal
 * words, unless the sentence denies them, and an opening "yes" to a question
 * that asks about an obligation, which asserts it without any modal word.
 *
 * @param sentence  Sentence to read; NULL reads as empty.
 * @param question  Question being answered; NULL reads as empty.
 * @return The level as an int value, NULL when the sentence asserts none.
 */

sp_val *normative_claims_claim_level(const char *sentence, const char *question);

/**
 * @brief Finds the technical identifiers the answer introduces and nothing grounds.
 *
 * Three things can be behind a name: the retrieved clauses, the code the turn
 * read and the operator's request. Code and the request ground a name only
 * for saying which implementation entity is meant; a name credited to the
 * standard must be in the retrieved clauses.
 *
 * @param answer     Answer text.
 * @param evidence   Evidence of the turn.
 * @param permitted  Names the turn read out of a repository; may be NULL.
 * @param binding    Standard binding, for recognising the standard as the
 *                   speaker of a sentence; may be NULL.
 * @param requested  Names the operator's request uses; may be NULL.
 * @return List of dicts with "kind", "identifier", "read_from_code" and
 *         "provenance"; empty when nothing was retrieved. NULL with a pending
 *         error on failure.
 */

sp_val *normative_claims_identifier_findings(const char *answer,
					     const struct normative_evidence *evidence,
					     const struct sp_set *permitted,
					     const sp_val *binding,
					     const struct sp_strv *requested);

/**
 * @brief Finds a conclusion stronger than the evidence it rests on.
 *
 * Compared against the provisions the answer cites, each capped by what its
 * printed role may impose, not against the strongest thing retrieved.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @param question  Question being answered; may be NULL.
 * @return List of at most one dict with "kind", "sentence", "claimed" and
 *         "supported". NULL with a pending error on failure.
 */

sp_val *normative_claims_modality_findings(const char *answer,
					   const struct normative_evidence *evidence,
					   const char *question);

/**
 * @brief Checks the principal conclusion against the evidence, and against itself.
 *
 * Fires when an affirmative opening is reversed further down the answer, or
 * when every provision the answer cites is a restrictive requirement.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @param question  Question being answered; unused, may be NULL.
 * @return List of at most one dict with "kind", "sentence", "contradicted_by"
 *         and "source". NULL with a pending error on failure.
 */

sp_val *normative_claims_coherence_findings(const char *answer,
					    const struct normative_evidence *evidence,
					    const char *question);

/**
 * @brief Finds a bound asserted where no retrieved clause states one.
 *
 * Only when the question asks for a bound. Structural enumeration is not
 * normative cardinality: the bound has to come from a clause.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @param question  Question being answered; may be NULL.
 * @return List of at most one dict with "kind", "sentence" and "asserted".
 */

sp_val *normative_claims_cardinality_findings(const char *answer,
					      const struct normative_evidence *evidence,
					      const char *question);

/**
 * @brief Finds a named provision credited with a force its role cannot carry.
 *
 * A claim about one provision ("Observation 8.4.1.1-1 is a binding
 * requirement") is judged on that provision, whatever else the answer cites.
 * An ambiguous citation is left to the ambiguity check.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @return List of dicts with "kind", "reference", "role", "claimed",
 *         "supported" and "sentence", one per provision. NULL with a pending
 *         error on failure.
 */

sp_val *normative_claims_attribution_findings(const char *answer,
					      const struct normative_evidence *evidence);

/**
 * @brief Finds the citations that name more than one provision.
 *
 * A document may number each kind independently, so a bare number can name a
 * Rule and a Recommendation of different modality; the reference is reported
 * instead of one being picked.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @return List of dicts with "kind", "reference" and "candidates" (list of
 *         str). NULL with a pending error on failure.
 */

sp_val *normative_claims_ambiguity_findings(const char *answer,
					    const struct normative_evidence *evidence);

/**
 * @brief Finds a field placed where no retrieved description puts it.
 *
 * Only fields the evidence itself positions ("IRM, bit [40]") are checked,
 * and a claim stands if it matches any position stated for that name.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @return List of dicts with "kind", "identifier", "claimed" and "stated".
 */

sp_val *normative_claims_position_findings(const char *answer,
					   const struct normative_evidence *evidence);

/**
 * @brief Runs every check on an answer.
 *
 * @param answer     Answer text.
 * @param evidence   Evidence of the turn.
 * @param question   Question being answered; may be NULL.
 * @param permitted  Names the turn read out of a repository; may be NULL.
 * @param binding    Standard binding; may be NULL.
 * @param requested  Names the operator's request uses; may be NULL.
 * @return The findings of the ambiguity, identifier, modality, coherence,
 *         cardinality, attribution and position checks, in that order. NULL
 *         with a pending error on failure.
 */

sp_val *normative_claims_findings(const char *answer, const struct normative_evidence *evidence,
				  const char *question, const struct sp_set *permitted,
				  const sp_val *binding, const struct sp_strv *requested);

/**
 * @brief Gives the answer, the part the evidence supports, or a note on why it is withheld.
 *
 * A name nothing grounds condemns the statements that use it, not every claim
 * beside them. When names are the only problem, those statements are withheld
 * and the rest stands, provided the rest still cites a retrieved provision
 * and passes every check on its own. Anything else is withheld whole.
 *
 * @param answer     Answer text.
 * @param evidence   Evidence of the turn.
 * @param question   Question being answered; may be NULL.
 * @param permitted  Names the turn read out of a repository; may be NULL.
 * @param binding    Standard binding; may be NULL.
 * @param requested  Names the operator's request uses; may be NULL.
 * @param problems   Receives the findings, an empty list when there is none.
 * @param fired      Receives whether the answer was changed or withheld.
 * @return answer itself when it stands, else its replacement. NULL with a
 *         pending error on failure.
 */

const char *normative_claims_guard(const char *answer, const struct normative_evidence *evidence,
				   const char *question, const struct sp_set *permitted,
				   const sp_val *binding, const struct sp_strv *requested,
				   sp_val **problems, bool *fired);

#endif
