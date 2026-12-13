/* SPDX-License-Identifier: Apache-2.0 */
/*
 * When a position nobody stated is nevertheless the only one there is. See
 * structural_entailment.h.
 */

#include <client/evidence/structural_entailment.h>

/**
 * @brief Creates a member.
 *
 * Takes the optional fields too, because callers build members from what a
 * ledger holds for all three.
 *
 * @param label   Name of the component.
 * @param offset  Its established offset; NULL for none.
 * @param length  Its established length; NULL for none.
 * @return The member.
 */

struct member *member_new(const char *label, sp_val *offset, sp_val *length)
{
	struct member *self = SP_NEW(struct member);

	self->label = label;
	self->offset = offset;
	self->length = length;

	return self;
}

/**
 * @brief Creates a proof with nothing decided beyond its verdict.
 *
 * @param entailed  Whether the placement follows.
 * @return The proof, with "" reason, empty lists and every other field unset.
 */

struct proof *proof_new(bool entailed)
{
	struct proof *self = SP_NEW(struct proof);

	self->entailed = entailed;
	self->reason = "";
	self->candidates = spv_list();
	self->occupied = spv_list();

	return self;
}

/**
 * @brief Gives the interval a closed proof establishes.
 *
 * @param self  The proof.
 * @param low   Receives the first unit of the interval.
 * @param high  Receives the last unit of the interval.
 * @return false, leaving `low` and `high` alone, when nothing is entailed.
 */

bool proof_interval(const struct proof *self, int64_t *low, int64_t *high)
{
	if (!self->entailed)
		return false;

	*low = spv_as_int(self->low, 0);
	*high = spv_as_int(self->high, 0);

	return true;
}

/**
 * @brief Builds a proof that did not close.
 *
 * @param reason     Which established fact was missing or contradictory.
 * @param extent     The container's extent; NULL when not reached.
 * @param width      The candidate's width; NULL when not reached.
 * @param occupied   Intervals already taken; NULL for none.
 * @param candidates Placements that fit; NULL for none.
 * @param accounted  Whether the members account for the container exactly.
 * @return The proof, not entailed.
 */

static struct proof *fails(const char *reason, sp_val *extent, sp_val *width, sp_val *occupied,
			   sp_val *candidates, bool accounted)
{
	struct proof *found = proof_new(false);

	found->reason = reason;
	found->extent = extent;
	found->width = width;
	found->accounted = accounted;

	if (occupied)
		found->occupied = occupied;

	if (candidates)
		found->candidates = candidates;

	return found;
}

/**
 * @brief Builds a `[low, high]` interval.
 *
 * @param low   First unit.
 * @param high  Last unit.
 * @return The two-item list.
 */

static sp_val *interval(int64_t low, int64_t high)
{
	return spv_list_of(2, spv_int(low), spv_int(high));
}

/**
 * @brief Gives the one interval a candidate can occupy, or a proof that there is none.
 *
 * Only members with both an offset and a length constrain anything; one with
 * a length and no offset still has to be accounted for, because a container
 * with room for it has room for the candidate somewhere else too.
 *
 * @param candidate  The component to place; only its label and length are read.
 * @param members    The other components the evidence names
 *                   (struct member *); one with the candidate's label is skipped.
 * @param extent     The container's extent, an int value; NULL when not established.
 * @return The proof: entailed with its interval, or not, with the reason.
 */

struct proof *structural_entailment_unique_placement(const struct member *candidate,
						     const struct sp_vec *members,
						     const sp_val *extent)
{
	int64_t total, width, sum = 0, start;
	sp_val *extent_val, *width_val, *occupied, *candidates, *before, *after;
	bool unknown_length = false;
	struct proof *found;
	size_t i;

	if (!extent || spv_as_int(extent, 0) <= 0)
		return fails(STRUCTURAL_ENTAILMENT_NO_CONTAINER_EXTENT, NULL, NULL, NULL, NULL,
			     false);

	total = spv_as_int(extent, 0);
	extent_val = spv_int(total);

	/*
	 * The label is real, the spare room is real, and the width that would
	 * make the placement forced was never established.
	 */

	if (!candidate->length || spv_as_int(candidate->length, 0) <= 0)
		return fails(STRUCTURAL_ENTAILMENT_NO_CANDIDATE_WIDTH, extent_val, NULL, NULL,
			     NULL, false);

	width = spv_as_int(candidate->length, 0);
	width_val = candidate->length;
	occupied = spv_list();

	for (i = 0; members && i < members->len; i++) {
		const struct member *member = static_cast<const struct member*>(members->items[i]);
		int64_t low, high;

		if (sp_streq(member->label, candidate->label))
			continue;

		if (!member->offset)
			continue;

		if (!member->length || spv_as_int(member->length, 0) <= 0)
			return fails(STRUCTURAL_ENTAILMENT_NO_MEMBER_EXTENT, extent_val, width_val,
				     NULL, NULL, false);

		low = spv_as_int(member->offset, 0);
		high = low + spv_as_int(member->length, 0) - 1;

		if (low < 0 || high >= total)
			return fails(STRUCTURAL_ENTAILMENT_MEMBER_OUTSIDE_CONTAINER, extent_val,
				     width_val, NULL, NULL, false);

		spv_append(occupied, interval(low, high));
	}

	spv_sort(occupied, NULL, NULL);

	for (i = 0; i + 1 < spv_len(occupied); i++) {
		before = spv_at(occupied, (int64_t)i);
		after = spv_at(occupied, (int64_t)i + 1);

		/*
		 * The established positions contradict each other, so nothing
		 * can be derived from them. Fail closed rather than pick a
		 * reading.
		 */

		if (spv_as_int(spv_at(after, 0), 0) <= spv_as_int(spv_at(before, 1), 0))
			return fails(STRUCTURAL_ENTAILMENT_OVERLAPPING_MEMBERS, extent_val,
				     width_val, occupied, NULL, false);
	}

	/*
	 * Every component the evidence names must have a length, and together
	 * they must account for the container exactly. Without that the record
	 * may hold something nobody mentioned, and "the only free interval" is
	 * not a fact about the record, only about the part of it that was
	 * described.
	 */

	for (i = 0; members && i < members->len; i++) {
		const struct member *member = static_cast<const struct member*>(members->items[i]);

		if (sp_streq(member->label, candidate->label))
			continue;

		if (!member->length)
			unknown_length = true;
		else
			sum += spv_as_int(member->length, 0);
	}

	if (unknown_length || sum + width != total)
		return fails(STRUCTURAL_ENTAILMENT_MEMBERS_DO_NOT_ACCOUNT_FOR_EXTENT, extent_val,
			     width_val, occupied, NULL, false);

	candidates = spv_list();

	for (start = 0; start < total - width + 1; start++) {
		bool taken = false;

		SPV_LIST_FOREACH(occupied, before) {
			if (start <= spv_as_int(spv_at(before, 1), 0) &&
			    start + width - 1 >= spv_as_int(spv_at(before, 0), 0)) {
				taken = true;
				break;
			}
		}

		if (!taken)
			spv_append(candidates, interval(start, start + width - 1));
	}

	if (!spv_len(candidates))
		return fails(STRUCTURAL_ENTAILMENT_NO_PLACEMENT_FITS, extent_val, width_val,
			     occupied, NULL, true);

	if (spv_len(candidates) > 1)
		return fails(STRUCTURAL_ENTAILMENT_PLACEMENT_NOT_UNIQUE, extent_val, width_val,
			     occupied, candidates, true);

	found = proof_new(true);
	found->low = spv_at(spv_at(candidates, 0), 0);
	found->high = spv_at(spv_at(candidates, 0), 1);
	found->reason = STRUCTURAL_ENTAILMENT_DETERMINISTIC_ENTAILMENT;
	found->candidates = candidates;
	found->occupied = occupied;
	found->extent = extent_val;
	found->width = width_val;
	found->accounted = true;

	return found;
}
