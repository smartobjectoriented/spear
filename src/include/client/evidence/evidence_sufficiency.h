/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * When retrieved evidence is enough to stand a conclusion on.
 *
 * Once each provision is its own unit, two questions appear that only a
 * person can answer: which provision does a conclusion rest on, and does it
 * rest on one or on several together?
 *
 *     [[A]]        A alone is sufficient
 *     [[A], [B]]   either A or B independently suffices
 *     [[A, B]]     A and B are required together
 *
 * The identities are what the document prints, never a source id, which only
 * names a unit inside one extraction.
 *
 * Nothing here decides sufficiency: it applies decisions made elsewhere.
 * Throughout, `sets` is a list of lists of printed identities, and `ranks` a
 * dict from a printed identity to the rank it was found at, or to None when
 * it was not found at all.
 */

#ifndef EVIDENCE_EVIDENCE_SUFFICIENCY_H
#define EVIDENCE_EVIDENCE_SUFFICIENCY_H

#include <common/sp.h>

/**
 * @brief Tells whether at least one acceptable set is entirely present in this evidence.
 *
 * An empty list of sets names no evidence and nothing can cover it. An empty
 * set inside the list is not treated as satisfied.
 *
 * @param sets       The acceptable sets; NULL reads as none.
 * @param retrieved  The printed identities retrieved; NULL reads as none.
 * @return true when some non-empty set is wholly retrieved.
 */

bool evidence_sufficiency_is_covered(const sp_val *sets, const Strv *retrieved);

/**
 * @brief Gives the smallest rank at which some acceptable set is wholly retrieved.
 *
 * For a joint set the answer is the rank of its last member: the set arrives
 * when the later one does.
 *
 * @param sets   The acceptable sets; NULL reads as none.
 * @param ranks  Where each identity was found.
 * @return The rank, as the value `ranks` holds; NULL when no set is complete.
 */

sp_val *evidence_sufficiency_first_covering_rank(const sp_val *sets, const sp_val *ranks);

/**
 * @brief Tells whether a window of this size would carry a complete set.
 *
 * @param sets   The acceptable sets.
 * @param ranks  Where each identity was found.
 * @param k      Size of the window.
 * @return true when some set is complete at rank `k` or before.
 */

bool evidence_sufficiency_covered_at(const sp_val *sets, const sp_val *ranks, int64_t k);

/**
 * @brief Gives the share of cases whose evidence a window of k would carry.
 *
 * A case that names no evidence is excluded rather than counted as a failure:
 * nothing was asked of retrieval.
 *
 * @param cases  List of `[sets, ranks]` pairs.
 * @param k      Size of the window.
 * @return The share as a float value; NULL when no case names evidence.
 */

sp_val *evidence_sufficiency_recall_at(const sp_val *cases, int64_t k);

/**
 * @brief Averages the reciprocal of the rank at which each case's evidence becomes complete.
 *
 * Not the rank of the first useful hit: a conclusion resting on two
 * provisions is not half-supported by one of them.
 *
 * @param cases  List of `[sets, ranks]` pairs.
 * @return The mean over the cases that name evidence; 0.0 when there is none.
 */

double evidence_sufficiency_mean_reciprocal_rank(const sp_val *cases);

#endif
