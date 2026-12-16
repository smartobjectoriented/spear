/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class CodeEvidenceLedger;
class CodeIdentifier;

/**
 * @brief Gives the tools whose results may ground an identifier.
 *
 * `edit_file` is absent on purpose: an edit echoes back what the model wrote,
 * and a draft may not ground itself.
 *
 * @return The shared set ("read_file", "search_corpus", "bash"), never modified.
 */

const Set *code_evidence_grounding_tools(void);

/**
 * @brief One name, and the answer to "why was this considered grounded?".
 */

class CodeIdentifier {
public:
	const char *form;     /**< The spelling first seen. */
	Set *files; /**< Files whose shown lines carried the name. */
	Set *tools; /**< Tools whose results carried the name. */

	/**
	 * @brief Creates an identifier seen nowhere yet.
	 *
	 * @param form  The spelling as the tool result printed it.
	 * @return The identifier, with empty `files` and `tools`.
	 */

	static CodeIdentifier *create(const char *form);

	/**
	 * @brief Gives the audit form of one identifier.
	 *
	 * @return A dict with "identifier", then "files" and "tools" as sorted lists.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Every identifier this turn's code-reading tools put in front of the model.
 */

class CodeEvidenceLedger {
public:
	Map *seen; /**< Normalised spelling -> CodeIdentifier *. */

	/**
	 * Files a result showed as `path:line:body`, whether or not the line
	 * carried an identifier: a line of pure punctuation grounds no name
	 * while still being content of its file.
	 */

	Set *located;

	/**
	 * @brief Creates an empty ledger.
	 *
	 * @return The ledger.
	 */

	static CodeEvidenceLedger *create();

	/**
	 * @brief Records one tool result, exactly as the model was shown it.
	 *
	 * The result only: a pattern the model searched for is a name it already
	 * believed in, and grounding on it would ground every invention that survives
	 * one fruitless search. A result of a tool outside
	 * code_evidence_grounding_tools() is ignored.
	 *
	 * @param name  Tool that produced the result.
	 * @param text  The result; NULL or "" records nothing.
	 * @return `self`.
	 */

	CodeEvidenceLedger *observe(const char *name, const char *text);

	/**
	 * @brief Gives the spellings, for the identifier check to permit.
	 *
	 * @return The `form` of every identifier seen.
	 */

	Set *identifiers() const;

	/**
	 * @brief Gives the files whose content a tool result named, line by line.
	 *
	 * Every `path:line:body` a result carried is content of that file, whatever
	 * the call's arguments named.
	 *
	 * @return `located` plus the files of every identifier.
	 */

	Set *files() const;

	/**
	 * @brief Tells whether a name was put in front of the model this turn.
	 *
	 * @param token  The name, in any spelling the normalisation folds together.
	 * @return true when its normalised spelling was seen.
	 */

	bool knows(const char *token) const;

	/**
	 * @brief Gives the audit's record, ordered so two runs write the same bytes.
	 *
	 * @return A list of CodeIdentifier::to_val() dicts, by sorted normalised spelling.
	 */

	sp_val *provenance() const;
};

#endif
