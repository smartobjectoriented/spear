/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * When retrieved evidence is enough to stand a conclusion on. See
 * evidence_sufficiency.h.
 */

#include <client/evidence/evidence_sufficiency.h>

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

bool evidence_sufficiency_is_covered(const sp_val *sets, const Strv *retrieved)
{
	Set *found = retrieved ? Set::from_strv(retrieved) : Set::create();
	sp_val *group, *item;

	SPV_LIST_FOREACH(sets, group) {
		bool whole = spv_truthy(group);

		SPV_LIST_FOREACH(group, item) {
			const char *identity = spv_as_str(item);

			if (!identity || !Set::has(found, identity)) {
				whole = false;
				break;
			}
		}

		if (whole)
			return true;
	}

	return false;
}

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

sp_val *evidence_sufficiency_first_covering_rank(const sp_val *sets, const sp_val *ranks)
{
	sp_val *best = NULL;
	sp_val *group, *item;

	SPV_LIST_FOREACH(sets, group) {
		sp_val *arrives = NULL;
		bool whole = true;

		if (!spv_truthy(group))
			continue;

		SPV_LIST_FOREACH(group, item) {
			sp_val *place = spv_get(ranks, spv_is_str(item) ? spv_as_str(item) :
								  spv_to_str(item));

			if (spv_is_none(place)) {
				whole = false;
				break;
			}

			if (!arrives || spv_cmp(place, arrives) > 0)
				arrives = place;
		}

		if (!whole)
			continue;

		if (!best || spv_cmp(arrives, best) < 0)
			best = arrives;
	}

	return best;
}

/**
 * @brief Tells whether a window of this size would carry a complete set.
 *
 * @param sets   The acceptable sets.
 * @param ranks  Where each identity was found.
 * @param k      Size of the window.
 * @return true when some set is complete at rank `k` or before.
 */

bool evidence_sufficiency_covered_at(const sp_val *sets, const sp_val *ranks, int64_t k)
{
	sp_val *arrives = evidence_sufficiency_first_covering_rank(sets, ranks);

	return arrives && spv_cmp(arrives, spv_int(k)) <= 0;
}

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

sp_val *evidence_sufficiency_recall_at(const sp_val *cases, int64_t k)
{
	int64_t scored = 0, covered = 0;
	sp_val *item;

	SPV_LIST_FOREACH(cases, item) {
		if (!spv_truthy(spv_at(item, 0)))
			continue;

		scored++;

		if (evidence_sufficiency_covered_at(spv_at(item, 0), spv_at(item, 1), k))
			covered++;
	}

	if (!scored)
		return NULL;

	return spv_float((double)covered / (double)scored);
}

/**
 * @brief Averages the reciprocal of the rank at which each case's evidence becomes complete.
 *
 * Not the rank of the first useful hit: a conclusion resting on two
 * provisions is not half-supported by one of them.
 *
 * @param cases  List of `[sets, ranks]` pairs.
 * @return The mean over the cases that name evidence; 0.0 when there is none.
 */

double evidence_sufficiency_mean_reciprocal_rank(const sp_val *cases)
{
	int64_t scored = 0;
	double total = 0.0;
	sp_val *item;

	SPV_LIST_FOREACH(cases, item) {
		sp_val *arrives;

		if (!spv_truthy(spv_at(item, 0)))
			continue;

		scored++;
		arrives = evidence_sufficiency_first_covering_rank(spv_at(item, 0),
								   spv_at(item, 1));

		if (spv_truthy(arrives))
			total += 1.0 / spv_as_float(arrives, 0.0);
	}

	if (!scored)
		return 0.0;

	return total / (double)scored;
}
