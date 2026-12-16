/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class PairSpec;

/**
 * @brief The authored pairs whose winning side answers and whose losing side refuses.
 *
 * @return Vector of PairSpec *, in declaration order; built once and shared.
 */

Vec *pair_spec_supported_supported_specs(void);

#endif
