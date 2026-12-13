/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A turn that asks whether code conforms is shaped, not merely filtered.
 *
 * A conformance question can be answered without the two things a
 * conformance answer is made of -- the clauses, and the code -- and still
 * look like an assessment. No guard fixes that, because the fault is not a
 * sentence: it is the shape of the turn. So this module shapes the turn:
 *
 *   - it recognises a conformance turn from the question, deterministically;
 *   - it asks the model for a per-clause form, once, in the bound-standard
 *     rule (cheap, and not what anything below relies on);
 *   - it keeps its own ledger of whether any source file was read; and
 *   - it appends an ASSESSMENT RECORD the model never sees and cannot write:
 *     the clauses read, the clauses the answer cites, the difference between
 *     the two in both directions, the files read, and whether any verdict
 *     has a leg to stand on.
 *
 * The record is built only from the turn's own ledgers. It states nothing
 * about the code, which no deterministic layer can judge; it states what was
 * and was not looked at. A turn that read no source file says so in its
 * first line, above everything else.
 */

#ifndef EVIDENCE_CONFORMANCE_MODE_H
#define EVIDENCE_CONFORMANCE_MODE_H

#include <common/sp.h>

#include <client/evidence/conformance_guard.h>

/**
 * @brief Gives the tools that read the tree.
 *
 * @return The shared set ("bash", "search_corpus", "read_file", "edit_file"),
 *         never modified.
 */

const struct sp_set *conformance_mode_code_tools(void);

/**
 * @brief Sent to the model on a conformance turn, as part of the bound-standard rule.
 */

#define CONFORMANCE_MODE_FORMAT_RULE                                                          \
	"CONFORMANCE TURN\n"                                                                  \
	"This question asks whether code conforms. Answer as one row per clause:\n"           \
	"  clause (as the standard numbers it) | what the code does, with file and line | "   \
	"status\n"                                                                            \
	"Status is one of: satisfied, violated, not assessed. Cite only clauses you "         \
	"retrieved.\n"                                                                        \
	"Do not conclude about the implementation as a whole; the record appended after "     \
	"your answer states what was and was not read."

/**
 * @brief Tells whether the question asks whether some code conforms.
 *
 * It has to ask (validate, verify, compliant, audit, check that...) and to
 * ask it about code (implementation, encoder, driver, function...).
 *
 * @param question  The user's question; NULL reads as "".
 * @return true when both are found.
 */

bool conformance_mode_is_conformance_turn(const char *question);

/**
 * @brief Which source files the tools actually put in front of the model.
 */

struct code_read_ledger {
	sp_val *tools;		/**< A dict: code-reading tool -> number of calls, an int. */
	struct sp_set *files;	/**< Source files the calls named for reading. */
};

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct code_read_ledger *code_read_ledger_new(void);

/**
 * @brief Reads one tool call.
 *
 * Paths are taken from the arguments only: a result is where a listing
 * prints the tree, and taking paths from there would credit the turn with
 * reading every file it had listed. A shell command is judged per stage, so
 * only stages that print a file's content are credited.
 *
 * @param self       Ledger to extend.
 * @param name       Tool called; one outside conformance_mode_code_tools()
 *                   is ignored.
 * @param arguments  The call's arguments, a dict; NULL for none.
 * @param text       The call's result; not read.
 * @return `self`.
 */

struct code_read_ledger *code_read_ledger_observe(struct code_read_ledger *self,
						  const char *name, const sp_val *arguments,
						  const char *text);

/**
 * @brief Tells whether any code-reading tool was called.
 *
 * @param self  Ledger to ask.
 * @return true when a file or a call was recorded.
 */

bool code_read_ledger_read_anything(const struct code_read_ledger *self);

/**
 * @brief Writes the assessment record: what was read, what was cited, what was not.
 *
 * @param answer       The answer, searched for the clauses it cites; NULL
 *                     reads as "".
 * @param clauses      Clauses read this turn.
 * @param code         Source files read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @return The record, several lines without a final newline.
 */

char *conformance_mode_record(const char *answer, const struct clause_ledger *clauses,
			      const struct code_read_ledger *code, const char *standard_id,
			      const char *revision);

/**
 * @brief Writes the answer the reader sees on a conformance turn.
 *
 * The answer, a rule, then the record. A turn that read no source file says
 * so above everything else, because everything else looks like an assessment
 * and is not one.
 *
 * @param answer       The model's answer; NULL reads as "".
 * @param clauses      Clauses read this turn.
 * @param code         Source files read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @return The rendered answer.
 */

char *conformance_mode_render(const char *answer, const struct clause_ledger *clauses,
			      const struct code_read_ledger *code, const char *standard_id,
			      const char *revision);

/**
 * @brief Lists the clauses this session established that the answer never accounts for.
 *
 * Naming a clause is not addressing it. A clause counts as addressed when
 * the sentence that names it also says where: a source file, with or without
 * a line. A citation reaches downwards and upwards through the dots of a
 * section number and never sideways across the dash of a rule: 8.4.1.1-2 and
 * 8.4.1.1-3 are two different obligations.
 *
 * @param answer   Everything the turn said; NULL reads as "".
 * @param carried  Clauses carried into the turn, rule suffix included; NULL
 *                 for none.
 * @return The carried clauses left unaddressed, in their order.
 */

struct sp_strv *conformance_mode_unaddressed_clauses(const char *answer,
						     const struct sp_strv *carried);

/**
 * @brief Writes the one message that sends a turn back to the rules it skipped.
 *
 * @param missing  Clauses left unaddressed; the first ten are listed.
 * @param carried  Clauses carried into the turn.
 * @return The message.
 */

char *conformance_mode_clause_demand(const struct sp_strv *missing,
				     const struct sp_strv *carried);

#endif
