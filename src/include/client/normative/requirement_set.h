/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What one grounded answer established, in a form the next turn can be held to.
 *
 * A two-prompt workflow is one task in two halves: the first asks what an
 * authoritative source requires, the second says "now make the code comply
 * with this". What travels between them is not the answer's prose but the set
 * of provisions the first turn actually retrieved, with their printed
 * citation, their normative force and their own words. It is built from the
 * evidence ledger, so it exists whether or not the answer survived the guards.
 *
 * Each requirement then has to reach a disposition before the second turn may
 * write, and the one thing a requirement may not do is disappear: UNDETERMINED
 * is there so that "I could not tell" never has to be spelled as silence.
 *
 * Three bounds keep this from modelling the whole document: only provisions
 * of requirement force are carried; only provisions this turn retrieved; and
 * when the answer survived and cited provisions by name, only those are in
 * scope, the rest being carried as excluded.
 */

#ifndef NORMATIVE_REQUIREMENT_SET_H
#define NORMATIVE_REQUIREMENT_SET_H

#include <common/sp.h>

struct standard_answer_policy;

/**
 * @brief What became of one requirement.
 */

enum disposition {
	DISPOSITION_SATISFIED_ALREADY,       /**< the code already does this */
	DISPOSITION_CHANGE_PLANNED,          /**< a change is intended */
	DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION, /**< source changed, nothing proved it yet */
	DISPOSITION_CHANGE_IMPLEMENTED,      /**< the change was made, as the harness observed */
	DISPOSITION_EXPLICITLY_OUT_OF_SCOPE, /**< deliberately not supported, said plainly */
	DISPOSITION_UNDETERMINED,            /**< could not be decided */
};

/**
 * @brief Gives the stored spelling of a disposition.
 *
 * @param disposition  Disposition.
 * @return "satisfied_already", "change_planned",
 *         "code_changed_awaiting_validation", "change_implemented",
 *         "explicitly_out_of_scope" or "undetermined".
 */

const char *disposition_str(enum disposition disposition);

/**
 * @brief Reads a disposition from its stored spelling.
 *
 * @param value        Spelling, as disposition_str() gives it.
 * @param disposition  Receives the disposition.
 * @return false when value is not one of the spellings.
 */

bool disposition_parse(const char *value, enum disposition *disposition);

/**
 * @brief Gives the dispositions that leave work unfinished.
 *
 * Done is not honest while a requirement is still in one of them.
 *
 * @return The spellings of CHANGE_PLANNED, CODE_CHANGED_AWAITING_VALIDATION
 *         and UNDETERMINED.
 */

const struct sp_set *requirement_set_unfinished(void);

/**
 * @brief Gives the dispositions a turn may state through the plan tool.
 *
 * CHANGE_IMPLEMENTED is absent on purpose: whether a change was made is a
 * fact about the tree, observed by the harness.
 *
 * @return The spellings of SATISFIED_ALREADY, CHANGE_PLANNED,
 *         EXPLICITLY_OUT_OF_SCOPE and UNDETERMINED.
 */

const struct sp_set *requirement_set_stated(void);

/*
 * How many provisions may be carried when the answer named none of them. A
 * cap, not a judgement: a set this size is a task contract.
 */

#define REQUIREMENT_SET_CARRY_LIMIT 12

/**
 * @brief Lists the provisions a piece of text names, normalised for comparison.
 *
 * A citation is a number introduced by a provision word ("Rule 8.4.1.1-3",
 * "Table 8.3-1", "section 8.5") or by "§".
 *
 * @param text  Text to read; NULL reads as empty.
 * @return The cited numbers, in lower case.
 */

struct sp_set *requirement_set_citations_in(const char *text);

/**
 * @brief Gives the clause a provision conditions its obligation on, if any.
 *
 * The clause opened by the first ordinary connective (when, after, if,
 * unless, upon, ...), kept whole and in the provision's own words.
 *
 * @param text  Provision text; NULL reads as empty.
 * @return The clause, blanks collapsed, at most 200 code points; "" for an
 *         unconditional provision.
 */

const char *requirement_set_trigger_of(const char *text);

/**
 * @brief Lists the members of a coordinated list a provision states, if any.
 *
 * Inferred from the provision's own words: "one for each of A, B or C" states
 * that A, B and C are three cases of one obligation.
 *
 * @param text  Provision text; NULL reads as empty.
 * @return The members of the first such list, each once, in order; empty when
 *         there is no list of at least two.
 */

struct sp_strv *requirement_set_family_of(const char *text);

/*
 * An origin that begins with this is carried for the record, not for closure:
 * the turn is not asked to disposition it and the gate does not wait for it.
 */

#define REQUIREMENT_NOT_REQUIRED "retrieved,"

/**
 * @brief One provision the earlier turn established, and what became of it.
 *
 * A value: recording a disposition replaces the requirement in its set.
 */

struct requirement {
	const char *key;         /**< printed key, e.g. "Rule 8.4.1.1-3" */
	const char *section;
	const char *source_id;
	const char *force;       /**< "requirement" */
	const char *statement;   /**< the provision's own words, capped */
	struct sp_strv *members; /**< the cases the provision lists as one family */
	const char *trigger;     /**< what it conditions its obligation on, in its own words */

	/**
	 * Why this provision is in the set: "cited", or, for the ones that
	 * did not make the cut, the reason they were left out.
	 */

	const char *origin;
	const char *disposition; /**< a disposition_str() spelling */
	const char *note;
	bool stated;             /**< whether the turn said this, as against never mentioning it */

	/**
	 * List of {"disposition", "note", "by"} dicts: every disposition given,
	 * in order. The latest one is the requirement's state.
	 */

	sp_val *history;
};

/**
 * @brief Creates a requirement with only its key set.
 *
 * @param key  Printed key.
 * @return A requirement with force "requirement", origin "cited", disposition
 *         undetermined, not stated, no members and an empty history.
 */

struct requirement *requirement_new(const char *key);

/**
 * @brief Tells whether this requirement is part of what the turn must close.
 *
 * @param self  Requirement.
 * @return false when its origin marks it as carried for the record only.
 */

bool requirement_required(const struct requirement *self);

/**
 * @brief Tells whether a requirement in scope is still unfinished.
 *
 * @param self  Requirement.
 * @return true when it is required and its disposition is an unfinished one.
 */

bool requirement_open(const struct requirement *self);

/**
 * @brief Gives a requirement as a dict.
 *
 * @param self  Requirement.
 * @return {"key", "section", "source_id", "force", "statement", "members",
 *         "trigger", "origin", "disposition", "note", "stated", "history"}.
 */

sp_val *requirement_to_val(const struct requirement *self);

/**
 * @brief Reads a requirement back from its dict.
 *
 * @param raw  Dict as requirement_to_val() gives it; anything else reads as an
 *             empty dict, and a missing or empty field takes its default.
 * @return The requirement.
 */

struct requirement *requirement_from_val(const sp_val *raw);

/**
 * @brief The task contract one turn hands the next, with its provenance.
 */

struct requirement_set {
	struct sp_vec *items; /**< struct requirement *, in scope and excluded alike */
	const char *origin;   /**< which turn published it, for a reader of the record */
};

/**
 * @brief Creates a requirement set.
 *
 * @param items   Vector of struct requirement *; NULL gives an empty set.
 * @param origin  Turn that published it; NULL reads as "".
 * @return The set.
 */

struct requirement_set *requirement_set_new(struct sp_vec *items, const char *origin);

/**
 * @brief Counts the requirements in scope.
 *
 * The excluded ones are carried for the record and are not counted.
 *
 * @param self  Set.
 * @return How many items are required.
 */

size_t requirement_set_len(const struct requirement_set *self);

/**
 * @brief Lists the requirements in scope, by printed key.
 *
 * @param self  Set.
 * @return The keys, in item order.
 */

struct sp_strv *requirement_set_keys(const struct requirement_set *self);

/**
 * @brief Finds a requirement by its printed key.
 *
 * @param self  Set.
 * @param key   Printed key; blanks around it and case are ignored.
 * @return The first item with that key, or NULL.
 */

struct requirement *requirement_set_get(const struct requirement_set *self, const char *key);

/**
 * @brief Lists the requirements that are in scope and unfinished.
 *
 * @param self  Set.
 * @return Vector of struct requirement *.
 */

struct sp_vec *requirement_set_open_items(const struct requirement_set *self);

/**
 * @brief Lists the requirements in scope for closure.
 *
 * @param self  Set.
 * @return Vector of struct requirement *.
 */

struct sp_vec *requirement_set_required(const struct requirement_set *self);

/**
 * @brief Lists the requirements carried for the record, with why.
 *
 * @param self  Set.
 * @return Vector of struct requirement *.
 */

struct sp_vec *requirement_set_excluded(const struct requirement_set *self);

/**
 * @brief Lists the in-scope requirements this turn has said nothing at all about.
 *
 * @param self  Set.
 * @return Vector of struct requirement *.
 */

struct sp_vec *requirement_set_unstated(const struct requirement_set *self);

/**
 * @brief Finds the carried requirement a plan item's citation refers to.
 *
 * Written against what a model actually writes in that field, which is rarely
 * the bare printed key: "<document> <revision> §<section>, p.<page>, source
 * <handle>". Tried in turn: the retrieval handle, the printed key, the
 * ordinal or the recorded section, the section the provision is printed
 * under, and a broader section that contains it.
 *
 * @param self      Set.
 * @param citation  The citation as written; NULL reads as empty.
 * @return The first item it refers to, or NULL.
 */

struct requirement *requirement_set_match(const struct requirement_set *self,
					  const char *citation);

/**
 * @brief Records what became of one requirement.
 *
 * The item, found by key or else by citation, is replaced in the set by a
 * copy with the new disposition, marked as stated, its history extended.
 *
 * @param self         Set.
 * @param key          Printed key or citation of the requirement.
 * @param disposition  New disposition, as disposition_str() spells it.
 * @param note         Why; NULL or "" keeps the item's note. The history entry
 *                     keeps its first 200 code points.
 * @param by           Who says so: "model" for what the turn stated (NULL reads
 *                     as that), "harness" for what was observed.
 * @return The replacing item, or NULL when nothing matches.
 */

struct requirement *requirement_set_dispose(struct requirement_set *self, const char *key,
					    const char *disposition, const char *note,
					    const char *by);

/**
 * @brief Gives the set as a dict.
 *
 * @param self  Set.
 * @return {"schema_version": 1, "origin", "items": list of requirement dicts}.
 */

sp_val *requirement_set_to_val(const struct requirement_set *self);

/**
 * @brief Reads a set back from its dict.
 *
 * @param raw  Dict as requirement_set_to_val() gives it.
 * @return The set; an empty one when raw is not a dict of schema version 1.
 */

struct requirement_set *requirement_set_from_val(const sp_val *raw);

/**
 * @brief Lists the requirements the turn changed its mind about, and how often.
 *
 * Only what the turn itself stated counts, not what the harness observed.
 *
 * @param self  Set.
 * @return Dict from a printed key to the list of dispositions the turn gave it,
 *         for the items it dispositioned more than once.
 */

sp_val *requirement_set_revisions(const struct requirement_set *self);

/**
 * @brief Counts how many times the turn stated a disposition for an item.
 *
 * @param self  Set.
 * @param item  Requirement.
 * @return The number of history entries made by the model.
 */

int64_t requirement_set_stated_revisions(const struct requirement_set *self,
					 const struct requirement *item);

/**
 * @brief Gives the requirement table a review owes its reader.
 *
 * @param self  Set.
 * @return List of dicts {"requirement", "revisions", "force", "evidence",
 *         "statement", "disposition", "note", "stated"}, one per item.
 */

sp_val *requirement_set_matrix(const struct requirement_set *self);

/**
 * @brief Builds the requirement set a bound turn established, from its own evidence.
 *
 * Built from the provision ledger of the policy's claim evidence rather than
 * from the reply, so a turn whose answer was withheld still hands its
 * successor a contract. When the answer survived and named provisions, those
 * are the set, and the other requirement-force provisions retrieved are
 * carried as excluded, capped. When it named none, the requirement-force
 * provisions the turn retrieved are the set, capped. Items are ordered by
 * section, then by printed key.
 *
 * @param policy  Answer policy of the turn; NULL gives an empty set.
 * @param answer  The turn's final answer; NULL reads as empty.
 * @param origin  What to record as the publishing turn; NULL reads as "".
 * @param limit   Cap on carried provisions: REQUIREMENT_SET_CARRY_LIMIT unless
 *                the caller has a reason.
 * @return The set, empty when the turn retrieved no requirement.
 */

struct requirement_set *requirement_set_publish(const struct standard_answer_policy *policy,
						const char *answer, const char *origin,
						int64_t limit);

/**
 * @brief Tells whether a turn points at what the previous one established.
 *
 * Deliberately narrow: a demonstrative with nothing of its own to name, or an
 * explicit word for the thing that was just established. A new,
 * self-contained task names its own subject and inherits nothing.
 *
 * @param question  The turn's request; NULL reads as empty.
 * @return true when it refers back.
 */

bool requirement_set_refers_back(const char *question);

#endif
