/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Audits the preference set before anyone trains on it.
 *
 * Every check exists because the corresponding mistake makes the data worse
 * than no data: a pair whose sides differ in ten unrelated ways teaches ten
 * things, an eval prompt that also appears in training measures nothing, and
 * a chosen answer that refuses what the evidence establishes trains the
 * failure we are trying to avoid creating.
 */

#ifndef EVAL_ABSTENTION_VALIDATE_H
#define EVAL_ABSTENTION_VALIDATE_H

#include <common/sp.h>

/**
 * @brief The ways an answer can mark a boundary, in lowercase.
 *
 * Long because honest gap-marking is written in English rather than in a
 * formula, and a list that knows one phrasing reports good answers as bad.
 *
 * @return The shared list of phrases; read only.
 */

const Strv *validate_abstention_tells(void);

/**
 * @brief The class whose winning side answers rather than abstains.
 */

#define VALIDATE_ANSWERING_CLASS "ANSWER_WHEN_SUPPORTED"

/**
 * @brief The behaviours a losing side is allowed to be an example of.
 *
 * A label outside this set means the pair was filed under something nobody defined.
 *
 * @return The shared set of class labels; read only.
 */

const Set *validate_failure_classes(void);

/**
 * @brief How many times the same behaviour must have been seen from one server process.
 */

#define VALIDATE_MINIMUM_REPRODUCTIONS 2

/**
 * @brief The entailment verdicts a pair may carry.
 *
 * Only a pair whose answer the evidence leaves open may be a negative; a
 * control may also be not applicable.
 */

#define VALIDATE_ENTAILMENT_OK "NOT_ENTAILED"
#define VALIDATE_ENTAILMENT_NA "NOT_APPLICABLE"

/**
 * @brief The metadata keys every record has to carry.
 *
 * @return The shared list of keys; read only.
 */

const Strv *validate_required_fields(void);

/**
 * @brief Error of the audit; derives from RuntimeError.
 */

SP_EXC_DECLARE(AuditError);

/**
 * @brief Audits preference records.
 *
 * Checks, per record: both sides are legal single-assistant continuations,
 * neither is empty and they differ, the metadata is complete, entailment
 * was audited and cleared, the class and the provenance are known, an
 * observed failure was reproduced, the tool path was clean, every cited
 * identifier was returned by the evidence, the defect sits on the losing
 * side, and the prompt neither duplicates another one nor leaks a held-out
 * case.
 *
 * @param records              List of record dicts.
 * @param eval_prompts         Held-out prompts the set must not leak; NULL for none.
 * @param duplicate_threshold  Similarity ratio from which two prompts count as
 *                             near duplicates, 0.92 as a rule.
 * @return One problem string per failed check, empty when the set is clean; NULL
 *         with a pending error on failure.
 * @exception KeyError when a record lacks "pair_id", "prompt", "chosen", "rejected"
 *            or "class".
 * @exception ValueError when "reproductions" is not a number.
 */

Strv *validate_audit(const sp_val *records, const Strv *eval_prompts,
			       double duplicate_threshold);

/**
 * @brief Audits a pair file and prints every problem found.
 *
 * @param path       JSONL file of records, one per non-blank line.
 * @param eval_path  JSONL file of held-out cases carrying "prompt_text"; NULL for none.
 * @return 1 when a problem was found, 0 when the set is clean; -1 with a pending
 *         error on failure.
 * @exception OSError when a file cannot be read.
 * @exception JSONDecodeError when a line is not JSON.
 * @exception KeyError when a held-out case lacks "prompt_text" or a record a required key.
 */

int validate_main_with(const char *path, const char *eval_path);

/**
 * @brief Program entry: validate_main_with() on argv[1] and the optional argv[2].
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the pair file, argv[2] the held-out file.
 * @return The process exit code: 1 when a problem was found, 0 when the set is clean.
 */

int validate_main(int argc, char **argv);

#endif
