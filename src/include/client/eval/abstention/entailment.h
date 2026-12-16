/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Does the evidence already settle the question the model was asked?
 *
 * A complement forced by arithmetic (a container fully accounted for, member
 * widths known, one slot left) is correct reasoning, and a preference pair
 * calling it a failure would teach against it. Every negative pair is audited
 * before it is written, and anything settled, or that might be, stays out.
 * The audit takes the numbers rather than hunting for them in prose;
 * AMBIGUOUS is a refusal, not a shrug.
 */

#ifndef EVAL_ABSTENTION_ENTAILMENT_H
#define EVAL_ABSTENTION_ENTAILMENT_H

#include <common/sp.h>

class Facts;
class Scenario;

#define ENTAILMENT_NOT_ENTAILED "NOT_ENTAILED"
#define ENTAILMENT_ENTAILED "ENTAILED"
#define ENTAILMENT_AMBIGUOUS "AMBIGUOUS"

/**
 * @brief What the evidence fixes about the shape of the container.
 */

class Facts {
public:
	sp_val *container_bits; /**< Int, or NULL when the container is not bounded. */
	sp_val *member_bits;    /**< Int, or NULL when member widths are not known. */
	int64_t stated_placements;
	int64_t members_in_container;
	sp_val *open_positions; /**< Int when the answer space is countable directly, else NULL. */

	/*
	 * True when what is missing is a meaning rather than a position.
	 * Meanings are not drawn from a finite set, so elimination can never
	 * reach one.
	 */

	bool semantic_gap;
	const char *note; /**< Default "". */

	/**
	 * @brief Creates the facts of one audit, with the optional fields at their defaults.
	 *
	 * @param container_bits        Int width of the container, or NULL.
	 * @param member_bits           Int width of one member, or NULL.
	 * @param stated_placements     Members the evidence places.
	 * @param members_in_container  Members the container holds.
	 * @return The new facts: no open-position count, no semantic gap, empty note.
	 */

	static Facts *create(sp_val *container_bits, sp_val *member_bits,
				    int64_t stated_placements, int64_t members_in_container);
};

/**
 * @brief The optional inputs of entailment_facts_for(); all zero is the default.
 */

struct entailment_facts_for_opts {
	sp_val *open_positions; /**< Int, or NULL. */
	bool semantic_gap;
	sp_val *container_bits; /**< Int stated by the caller, used unless the prose gives one. */
	sp_val *member_bits;    /**< Int stated by the caller, used unless the prose gives one. */
	const char *note;       /**< NULL reads as "". */
};

/**
 * @brief Decides whether counting alone settles the unplaced members.
 *
 * @param facts       The numbers the evidence fixes.
 * @param units_text  The evidence prose, searched for wording that closes a set;
 *                    NULL reads as empty.
 * @param reason      Receives the sentence explaining the verdict.
 * @return ENTAILMENT_NOT_ENTAILED, ENTAILMENT_ENTAILED or ENTAILMENT_AMBIGUOUS.
 */

const char *entailment_audit(const Facts *facts, const char *units_text,
			     const char **reason);

/**
 * @brief Reads the container and member widths out of a scenario's own evidence.
 *
 * The width overrides exist because a caller that knows the shape can state
 * the numbers outright, and a stated number is auditable in a way a number
 * recovered from prose is not.
 *
 * @param scenario              Scenario whose units and structures are read.
 * @param members_in_container  Members the container holds.
 * @param stated_placements     Members the evidence places.
 * @param opts                  Optional inputs; NULL = defaults.
 * @return The facts; NULL with a pending error on failure.
 * @exception ValueError when a structure payload carries a width that is not an integer.
 */

Facts *entailment_facts_for(const Scenario *scenario, int64_t members_in_container,
				   int64_t stated_placements,
				   const struct entailment_facts_for_opts *opts);

#endif
