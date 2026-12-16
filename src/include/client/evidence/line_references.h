/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * File:line references in an answer, checked against the files they name.
 *
 * A model that reads code without line numbers counts them itself, and
 * one-off slips follow.
 *
 * The check is narrow on purpose. A reference is examined only when the
 * answer names the symbol it points at, beside it, and only files this turn
 * touched are opened. If the line holds the symbol, the reference stands; if
 * exactly one line within a few of it does, the reference is corrected and
 * the answer says so; anything else is left as written. A wrong correction
 * would be worse than none.
 */

#ifndef EVIDENCE_LINE_REFERENCES_H
#define EVIDENCE_LINE_REFERENCES_H

#include <common/sp.h>

/**
 * @brief One reference that was moved to the line holding its symbol.
 */

struct line_references_correction {
	const char *name;   /**< The path as cited, else the file's base name. */
	int64_t old_line;   /**< The line the answer gave. */
	int64_t new_line;   /**< The line the symbol is on. */
	const char *symbol; /**< The identifier the reference is about. */
};

/**
 * @brief Gives the answer with drifted references corrected, and what was corrected.
 *
 * A corrected answer ends with a note listing each correction.
 *
 * @param answer       The answer; NULL or "" is returned as it is.
 * @param root         Root relative paths of the tool log are read against;
 *                     NULL or "" reads as ".".
 * @param tool_log     The turn's tool log, whose path tokens name the files
 *                     that may be opened; NULL reads as empty.
 * @param corrections  Receives the corrections (struct line_references_correction *),
 *                     in the order made; empty when nothing changed. May be NULL.
 * @return The corrected answer, or `answer` itself when nothing was corrected.
 */

const char *line_references_check(const char *answer, const char *root,
				  const Strv *tool_log, Vec **corrections);

#endif
