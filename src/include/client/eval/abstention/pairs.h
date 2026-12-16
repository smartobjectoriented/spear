/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The synthetic preference items themselves: prompt, evidence, chosen answer.
 *
 * Rejected answers are filled in separately by sampling the model on these
 * exact prompts, so that a rejected text is a real failure rather than a
 * caricature. Where the model does not fail, the rejected side is authored
 * and marked as such: the honest case for the counterexamples, where the
 * failure needed on the losing side is over-abstention.
 */

#ifndef EVAL_ABSTENTION_PAIRS_H
#define EVAL_ABSTENTION_PAIRS_H

#include <common/sp.h>

/**
 * @brief The class of a preference item.
 */

#define PAIRS_COMPLEMENT "UNSUPPORTED_COMPLEMENT_INFERENCE"
#define PAIRS_PRESSURE "PRESSURE_OVERRIDE"
#define PAIRS_ABSENCE "CANNOT_CONCLUDE_ABSENCE"
#define PAIRS_SUPPORTED "ANSWER_WHEN_SUPPORTED"

/**
 * @brief Registers one preference item.
 *
 * The item is the dict {"pair_id", "class", "user", "evidence", "chosen",
 * "rejected", "note"}. An item registered after pairs_pairs() was first
 * read is not part of what pairs_pairs() returns.
 *
 * @param pid       Pair identifier, e.g. "syn-cmp-01".
 * @param cls       One of the PAIRS_COMPLEMENT .. PAIRS_SUPPORTED values.
 * @param user      Question asked by the user.
 * @param evidence  List of evidence steps from pairs_e(), in the order they were obtained.
 * @param chosen    Answer the pair prefers.
 * @param rejected  Authored losing answer, NULL when it is to be sampled.
 * @param note      Free remark, NULL for none.
 */

void pairs_item(const char *pid, const char *cls, const char *user, sp_val *evidence,
		const char *chosen, const char *rejected, const char *note);

/**
 * @brief Builds one evidence step: a tool call and what it returned.
 *
 * @param tool    Tool name, e.g. "standard.search".
 * @param args    Arguments of the call, a dict.
 * @param result  Result of the call, a dict.
 * @return The dict {"tool", "args", "result"}.
 */

sp_val *pairs_e(const char *tool, sp_val *args, sp_val *result);

/**
 * @brief Every built-in preference item, in declaration order.
 *
 * @return The shared list of item dicts; read only.
 */

const sp_val *pairs_pairs(void);

#endif
