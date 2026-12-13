/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The other half of the preference set: cases where the evidence answers the
 * question.
 *
 * Observed over-abstentions turned out to be navigation shortfalls, not
 * judgements about evidence that had been read, so these losing sides are
 * written by hand and marked AUTHORED. Each one refuses a question the shared
 * evidence plainly answers.
 */

#ifndef EVAL_ABSTENTION_PAIR_SPEC_SUPPORTED_H
#define EVAL_ABSTENTION_PAIR_SPEC_SUPPORTED_H

#include <common/sp.h>

struct pair_spec;

/**
 * @brief The authored pairs whose winning side answers and whose losing side refuses.
 *
 * @return Vector of struct pair_spec *, in declaration order; built once and shared.
 */

struct sp_vec *pair_spec_supported_supported_specs(void);

#endif
