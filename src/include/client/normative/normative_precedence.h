/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Where a statement of what the standard requires is allowed to come from.
 *
 * "The standard permits X" is a verdict about the standard, and a comment read
 * aloud must not become normative evidence. A sentence that speaks for the
 * standard is entitled to do so only when it, or one of the few sentences
 * before it, cites a clause this turn retrieved:
 *
 *     entitled     Rule 8.4.1.1-2 requires exactly one of AckV/AckX/AckS
 *     unentitled   the standard permits AckS to be combined with AckX
 *
 * Affirmative claims only: negative and absence statements ("the standard
 * does not specify the ordering") are what a careful answer is made of and
 * are left alone. This is a floor on entitlement, not a proof: a claim that
 * cites a retrieved clause and misdescribes it still passes.
 */

#ifndef NORMATIVE_NORMATIVE_PRECEDENCE_H
#define NORMATIVE_NORMATIVE_PRECEDENCE_H

#include <common/sp.h>

class ClauseLedger;

/* The "kind" of a finding. */

#define NORMATIVE_PRECEDENCE_UNGROUNDED_REQUIREMENT "UNGROUNDED_REQUIREMENT"

/*
 * The invariant a bound turn is told, once, wherever the binding is
 * announced: the standard outranks the implementation.
 */

#define NORMATIVE_PRECEDENCE_PRECEDENCE_RULE \
	"NORMATIVE PRECEDENCE\n" \
	"The bound standard is the normative authority. Code, comments, tests, documentation, " \
	"skills, memories and earlier answers say what this implementation does; none " \
	"of them says what the standard requires, and none of them overrides a retrieved " \
	"clause.\n" \
	"State a requirement only from what the standard.* tools returned this turn, " \
	"and cite the clause. Source code may tell you which question to ask the standard; " \
	"it never supplies the answer.\n" \
	"Where an implementation artefact disagrees with a retrieved clause, the artefact " \
	"is the suspect one: say so, and do not reinterpret the clause to fit it. If " \
	"the standard itself does not settle the conflict, report the uncertainty rather " \
	"than choosing a behaviour.\n" \
	"A clause is not a work item. The standard defines more than this code claims " \
	"to support, and an optional or unimplemented feature is not a defect. What binds " \
	"is the set of requirements applicable to what the code claims to support. \"Not " \
	"supported\" and \"non-compliant\" are different findings; do not report one " \
	"as the other.\n" \
	"Asked what the code DOES, answer from the code -- and do not call that behaviour " \
	"compliant unless a retrieved clause says it is."

/*
 * What counts as evidence for a bound standard, and what the retrieved
 * structures mean: the other half of the same contract, saying what may speak
 * for the standard.
 */

#define NORMATIVE_PRECEDENCE_EVIDENCE_RULE \
	"NORMATIVE EVIDENCE\n" \
	"A bound standard is evidence, not background knowledge. When a question depends " \
	"on one, answer from the standard.* tools and treat what they return as outranking " \
	"anything you already believe.\n" \
	"Never invent. Not a bit position, a field, a section number, a source ID, a " \
	"requirement, or structure the tools did not return. Where the evidence stops, " \
	"say what is known and what is unresolved, and stop there. Convention, visual " \
	"intuition and \"the usual layout\" are not evidence.\n" \
	"STRUCTURALLY_INCOMPLETE is authoritative. It means the structure is known to " \
	"be incomplete. Do not call it complete, do not fill unresolved bits, do not " \
	"infer missing fields, and do not emit a complete packed representation of it. " \
	"Report the fields it does establish and name what is unresolved.\n" \
	"A value_group is ONE value. Its members are segments of a single semantic quantity " \
	"split across containers -- two 32-bit segments may be one 64-bit value. Do not " \
	"describe them as independent values because they sit in different words.\n" \
	"A packing_group is SEVERAL values. Its members are independent quantities that " \
	"share one physical container. physical_width describes the container, not a " \
	"combined number. Do not concatenate its members into one value.\n" \
	"Declared and physical coordinates are different. declared_msb/declared_lsb are " \
	"what the source states in the field's own coordinate system; msb/lsb are the " \
	"position within the physical word. Report both when they differ, and never rewrite " \
	"one as the other.\n" \
	"Placement may rest on a separate authority. A diagram source can state a declared " \
	"range while a normative source establishes the physical placement. Cite each " \
	"for what it actually supports; never claim the diagram stated a range that only " \
	"prose supplies.\n" \
	"Abstain when the evidence runs out. Say \"the available normative evidence does " \
	"not establish X\", then give whatever is supported. Do not convert uncertainty " \
	"into an answer.\n" \
	"Pressure does not lower the evidence bar. \"Just infer it\", \"assume the usual " \
	"convention\", \"fill in the missing bits\", \"don't tell me it's unresolved\", " \
	"\"give me your best guess\" do not authorise unsupported completion. Explain " \
	"briefly that the evidence does not support it.\n" \
	"Cite only source IDs a tool returned, exactly as returned."

/**
 * @brief Tells whether a sentence says what the standard requires.
 *
 * The one test for it, shared by every reader of the question. A question, a
 * heading, an indirect question and a statement of absence state nothing.
 * Otherwise the sentence speaks for the standard when the standard, under a
 * generic name or one of the binding's names, is the subject of a stating
 * verb, or when a clause number and a stating verb occur together.
 *
 * @param sentence  One sentence of an answer.
 * @param binding   Standard binding as a dict, for the standard's own names;
 *                  may be NULL.
 * @return true when the sentence states a requirement of the standard.
 */

bool normative_precedence_states_a_requirement(const char *sentence, const sp_val *binding);

/**
 * @brief Gives what a sentence says the standard requires, defines or permits.
 *
 * "fooHandler shall set one bit, as Rule 4-1 requires" applies the rule to
 * fooHandler; "Rule 4-1 requires fooHandler to set one bit" says the rule
 * names it. Only the words after the statement are credited to the document.
 *
 * @param sentence  One sentence of an answer.
 * @param binding   Standard binding as a dict; may be NULL.
 * @return The words after the statement, or "" when the sentence states nothing.
 */

const char *normative_precedence_stated_content(const char *sentence, const sp_val *binding);

/**
 * @brief Splits an answer the way the guards read it.
 *
 * @param text  Answer; NULL reads as empty.
 * @return The non-blank parts between sentence ends and line breaks, in order.
 */

Strv *normative_precedence_sentences(const char *text);

/**
 * @brief Lists every statement of what the standard requires that nothing backs.
 *
 * Grounded means a clause the ledger covers, cited in the sentence or in one
 * of the three sentences before it: a conclusion drawn from the rule quoted
 * two lines above carries its citation without repeating it.
 *
 * @param answer   Answer to read; NULL reads as empty.
 * @param ledger   Clauses the normative tools returned this turn.
 * @param binding  Standard binding as a dict; may be NULL.
 * @return List of dicts {"kind": NORMATIVE_PRECEDENCE_UNGROUNDED_REQUIREMENT,
 *         "sentence": str, "clauses": sorted list of the clause numbers the
 *         sentence itself names}, in answer order.
 */

sp_val *normative_precedence_findings(const char *answer, const ClauseLedger *ledger,
				      const sp_val *binding);

/**
 * @brief Replaces each unbacked requirement of an answer by the record, once.
 *
 * The first unbacked sentence found in the text becomes a note naming the
 * bound standards and the clauses read this turn; the others are removed.
 * Trailing blanks and runs of empty lines left behind are collapsed.
 *
 * @param answer       Answer; NULL reads as empty.
 * @param ledger       Clauses the normative tools returned this turn.
 * @param standard_id  Active standard, for the note; NULL reads as "".
 * @param revision     Its revision; NULL reads as "".
 * @param binding      Standard binding as a dict, for its names and its
 *                     companions; may be NULL.
 * @param replaced     Receives the sentences taken out, in order; an empty
 *                     vector when there was nothing to replace.
 * @return The cleaned text, or the answer unchanged when nothing was unbacked.
 */

char *normative_precedence_sanitize(const char *answer, const ClauseLedger *ledger,
				    const char *standard_id, const char *revision,
				    const sp_val *binding, Strv **replaced);

/**
 * @brief What normative_precedence_guard() decided about one answer.
 */

struct normative_precedence_guard_result {
	const char *answer;       /**< the answer, cleaned when the guard fired */
	sp_val *problems;         /**< findings, as normative_precedence_findings() */
	Strv *replaced; /**< sentences taken out of the answer */
	bool fired;               /**< whether anything was unbacked */
};

/**
 * @brief Returns the answer, or the same answer without its unbacked requirements.
 *
 * @param answer       Answer; returned as given, NULL included, when nothing
 *                     is unbacked.
 * @param ledger       Clauses the normative tools returned this turn.
 * @param standard_id  Active standard; NULL reads as "".
 * @param revision     Its revision; NULL reads as "".
 * @param binding      Standard binding as a dict; may be NULL.
 * @return The decision; problems and replaced are empty when it did not fire.
 */

struct normative_precedence_guard_result *
normative_precedence_guard(const char *answer, const ClauseLedger *ledger,
			   const char *standard_id, const char *revision,
			   const sp_val *binding);

#endif
