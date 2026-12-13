/* SPDX-License-Identifier: Apache-2.0 */
/*
 * When retrieved evidence is enough to stand a conclusion on. See
 * evidence_sufficiency.h.
 */

#include "evidence/evidence_sufficiency.h"

bool evidence_sufficiency_is_covered(const sp_val *sets, const struct sp_strv *retrieved)
{
	struct sp_set *found = retrieved ? sp_set_from_strv(retrieved) : sp_set_new();
	sp_val *group, *item;

	SPV_LIST_FOREACH(sets, group) {
		bool whole = spv_truthy(group);

		SPV_LIST_FOREACH(group, item) {
			const char *identity = spv_as_str(item);

			if (!identity || !sp_set_has(found, identity)) {
				whole = false;
				break;
			}
		}

		if (whole)
			return true;
	}

	return false;
}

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

bool evidence_sufficiency_covered_at(const sp_val *sets, const sp_val *ranks, int64_t k)
{
	sp_val *arrives = evidence_sufficiency_first_covering_rank(sets, ranks);

	return arrives && spv_cmp(arrives, spv_int(k)) <= 0;
}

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
