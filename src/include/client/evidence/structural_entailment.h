/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * When a position nobody stated is nevertheless the only one there is.
 *
 * If a twelve-octet record has two four-octet members at octets 0 and 8, and
 * a third member whose length is established as four, then octets 4..7 is not
 * a guess: it is the only interval that satisfies the constraints already
 * established, and refusing it would be refusing arithmetic.
 *
 * The rule is uniqueness, not plausibility, and it is deliberately hard to
 * satisfy. Every quantity it uses must already be in the ledger: the
 * container's extent, the candidate's own width, and the position and width
 * of every positioned member. If the constraints admit two placements, or
 * none, or if any input is missing, there is no proof. Nothing here prefers
 * the first gap, the lowest offset, or contiguous packing.
 */

#ifndef EVIDENCE_STRUCTURAL_ENTAILMENT_H
#define EVIDENCE_STRUCTURAL_ENTAILMENT_H

#include <common/sp.h>

class Member;
class Proof;

/**
 * @brief How a position came to be accepted, or that it was not.
 */

#define STRUCTURAL_ENTAILMENT_EXPLICIT "EXPLICIT"
#define STRUCTURAL_ENTAILMENT_DETERMINISTIC_ENTAILMENT "DETERMINISTIC_ENTAILMENT"
#define STRUCTURAL_ENTAILMENT_REJECTED "REJECTED"

/**
 * @brief Why a proof did not close.
 *
 * Reported rather than collapsed into a bare no, so a trace says which
 * established fact was missing.
 */

#define STRUCTURAL_ENTAILMENT_NO_CONTAINER_EXTENT "NO_CONTAINER_EXTENT"
#define STRUCTURAL_ENTAILMENT_NO_CANDIDATE_WIDTH "NO_CANDIDATE_WIDTH"
#define STRUCTURAL_ENTAILMENT_NO_MEMBER_EXTENT "NO_MEMBER_EXTENT"
#define STRUCTURAL_ENTAILMENT_OVERLAPPING_MEMBERS "OVERLAPPING_MEMBERS"
#define STRUCTURAL_ENTAILMENT_MEMBER_OUTSIDE_CONTAINER "MEMBER_OUTSIDE_CONTAINER"
#define STRUCTURAL_ENTAILMENT_MEMBERS_DO_NOT_ACCOUNT_FOR_EXTENT "MEMBERS_DO_NOT_ACCOUNT_FOR_EXTENT"
#define STRUCTURAL_ENTAILMENT_NO_PLACEMENT_FITS "NO_PLACEMENT_FITS"
#define STRUCTURAL_ENTAILMENT_PLACEMENT_NOT_UNIQUE "PLACEMENT_NOT_UNIQUE"

/**
 * @brief One component of a container, as far as the evidence establishes it.
 */

class Member {
public:
	const char *label;
	sp_val *offset; /**< Int value; NULL when no position is established. */
	sp_val *length; /**< Int value; NULL when no length is established. */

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

	static Member *create(const char *label, sp_val *offset, sp_val *length);
};

/**
 * @brief Whether a placement follows, and everything that decided it.
 */

class Proof {
public:
	bool entailed;
	sp_val *low;        /**< First unit of the interval; NULL unless entailed. */
	sp_val *high;       /**< Last unit of the interval; NULL unless entailed. */
	const char *reason; /**< A STRUCTURAL_ENTAILMENT_ reason; "" by default. */
	sp_val *candidates; /**< List of `[low, high]` placements that fit. */
	sp_val *occupied;   /**< List of `[low, high]` intervals already taken, sorted. */
	sp_val *extent;     /**< The container's extent; NULL when not reached. */
	sp_val *width;      /**< The candidate's width; NULL when not reached. */
	bool accounted;     /**< The members account for the container exactly. */

	/**
	 * @brief Creates a proof with nothing decided beyond its verdict.
	 *
	 * @param entailed  Whether the placement follows.
	 * @return The proof, with "" reason, empty lists and every other field unset.
	 */

	static Proof *create(bool entailed);

	/**
	 * @brief Gives the interval a closed proof establishes.
	 *
	 * @param low   Receives the first unit of the interval.
	 * @param high  Receives the last unit of the interval.
	 * @return false, leaving `low` and `high` alone, when nothing is entailed.
	 */

	bool interval(int64_t *low, int64_t *high) const;
};

/**
 * @brief Gives the one interval a candidate can occupy, or a proof that there is none.
 *
 * Only members with both an offset and a length constrain anything; one with
 * a length and no offset still has to be accounted for, because a container
 * with room for it has room for the candidate somewhere else too.
 *
 * @param candidate  The component to place; only its label and length are read.
 * @param members    The other components the evidence names
 *                   (Member *); one with the candidate's label is skipped.
 * @param extent     The container's extent, an int value; NULL when not established.
 * @return The proof: entailed with its interval, or not, with the reason.
 */

Proof *structural_entailment_unique_placement(const Member *candidate,
						     const Vec *members,
						     const sp_val *extent);

#endif
