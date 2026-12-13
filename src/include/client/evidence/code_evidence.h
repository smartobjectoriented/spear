/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Identifiers the turn read out of a repository, and nothing more.
 *
 * An identifier is grounded when its literal form was in content a
 * code-reading tool returned to the model during this turn, not when a file
 * somewhere in the repository contains it. Nothing here reads the filesystem
 * or a tool's arguments, and a result that only lists paths grounds nothing,
 * because a path is not content.
 *
 * What this grounds is existence only: a name carries no modality, no
 * authority and no clause. The normative ledger stays the only source of
 * those.
 */

#ifndef EVIDENCE_CODE_EVIDENCE_H
#define EVIDENCE_CODE_EVIDENCE_H

#include <common/sp.h>

/**
 * @brief Gives the tools whose results may ground an identifier.
 *
 * `edit_file` is absent on purpose: an edit echoes back what the model wrote,
 * and a draft may not ground itself.
 *
 * @return The shared set ("read_file", "search_corpus", "bash"), never modified.
 */

const struct sp_set *code_evidence_grounding_tools(void);

/**
 * @brief One name, and the answer to "why was this considered grounded?".
 */

struct code_identifier {
	const char *form;     /**< The spelling first seen. */
	struct sp_set *files; /**< Files whose shown lines carried the name. */
	struct sp_set *tools; /**< Tools whose results carried the name. */
};

/**
 * @brief Creates an identifier seen nowhere yet.
 *
 * @param form  The spelling as the tool result printed it.
 * @return The identifier, with empty `files` and `tools`.
 */

struct code_identifier *code_identifier_new(const char *form);

/**
 * @brief Gives the audit form of one identifier.
 *
 * @param self  The identifier.
 * @return A dict with "identifier", then "files" and "tools" as sorted lists.
 */

sp_val *code_identifier_to_val(const struct code_identifier *self);

/**
 * @brief Every identifier this turn's code-reading tools put in front of the model.
 */

struct code_evidence_ledger {
	struct sp_map *seen; /**< Normalised spelling -> struct code_identifier *. */

	/**
	 * Files a result showed as `path:line:body`, whether or not the line
	 * carried an identifier: a line of pure punctuation grounds no name
	 * while still being content of its file.
	 */

	struct sp_set *located;
};

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct code_evidence_ledger *code_evidence_ledger_new(void);

/**
 * @brief Records one tool result, exactly as the model was shown it.
 *
 * The result only: a pattern the model searched for is a name it already
 * believed in, and grounding on it would ground every invention that survives
 * one fruitless search. A result of a tool outside
 * code_evidence_grounding_tools() is ignored.
 *
 * @param self  The ledger.
 * @param name  Tool that produced the result.
 * @param text  The result; NULL or "" records nothing.
 * @return `self`.
 */

struct code_evidence_ledger *code_evidence_ledger_observe(struct code_evidence_ledger *self,
							   const char *name, const char *text);

/**
 * @brief Gives the spellings, for the identifier check to permit.
 *
 * @param self  The ledger.
 * @return The `form` of every identifier seen.
 */

struct sp_set *code_evidence_ledger_identifiers(const struct code_evidence_ledger *self);

/**
 * @brief Gives the files whose content a tool result named, line by line.
 *
 * Every `path:line:body` a result carried is content of that file, whatever
 * the call's arguments named.
 *
 * @param self  The ledger.
 * @return `located` plus the files of every identifier.
 */

struct sp_set *code_evidence_ledger_files(const struct code_evidence_ledger *self);

/**
 * @brief Tells whether a name was put in front of the model this turn.
 *
 * @param self   The ledger.
 * @param token  The name, in any spelling the normalisation folds together.
 * @return true when its normalised spelling was seen.
 */

bool code_evidence_ledger_knows(const struct code_evidence_ledger *self, const char *token);

/**
 * @brief Gives the audit's record, ordered so two runs write the same bytes.
 *
 * @param self  The ledger.
 * @return A list of code_identifier_to_val() dicts, by sorted normalised spelling.
 */

sp_val *code_evidence_ledger_provenance(const struct code_evidence_ledger *self);

#endif
