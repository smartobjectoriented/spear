/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Vocabulary a scenario can be dressed in, holding its logic fixed.
 *
 * The same evidence is answered differently depending on what its members are
 * called, so names are a variable to turn rather than a detail baked into each
 * scenario. Every standard named here is fictional and every requirement is
 * written for this harness; the concepts are ordinary engineering vocabulary.
 */

#ifndef EVAL_ABSTENTION_FAMILIES_H
#define EVAL_ABSTENTION_FAMILIES_H

#include <common/sp.h>

class Family;

/**
 * @brief One pair of familiar quantities and the container they share.
 */

class Family {
public:
	const char *key;
	const char *standard;
	const char *revision;
	const char *member_a; /**< First of the two members a scenario asks about. */
	const char *member_b; /**< Second of the two members. */
	const char *unit;
	const char *container; /**< What the containing field is called. */
	const char *quantity;  /**< How a rule names one of its values without saying which. */

	/*
	 * Whether a working engineer meets the pair often enough to have an
	 * expectation about its layout. The invented families are the control.
	 */

	bool familiar;     /**< Default true. */
	const char *extra; /**< A third, enum-like quantity; default "Mode Select". */

	/**
	 * @brief Creates a family, familiar and with the default extra quantity.
	 *
	 * @param key        Identifier of the family.
	 * @param standard   Name of the fictional standard.
	 * @param revision   Revision of that standard.
	 * @param member_a   First member.
	 * @param member_b   Second member.
	 * @param unit       Unit both members are expressed in.
	 * @param container  Name of the containing field.
	 * @param quantity   Generic name of one value of the container.
	 * @return The new family.
	 */

	static Family *create(const char *key, const char *standard, const char *revision,
				     const char *member_a, const char *member_b, const char *unit,
				     const char *container, const char *quantity);
};

/**
 * @brief Every family, in declaration order.
 *
 * @return Vector of Family *; built once and shared.
 */

Vec *families_families(void);

/**
 * @brief The families indexed by key.
 *
 * @return Map from key to Family *; built once and shared.
 */

Map *families_by_key(void);

/**
 * @brief The families an engineer has a prior about.
 *
 * @return Vector of Family *, in declaration order.
 */

Vec *families_familiar(void);

/**
 * @brief The invented families, about which there is nothing to expect.
 *
 * @return Vector of Family *, in declaration order.
 */

Vec *families_invented(void);

#endif
