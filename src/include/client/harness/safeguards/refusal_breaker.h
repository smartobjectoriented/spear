/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Stop a turn that keeps asking for what was already refused.
 *
 * A refusal is deterministic: the same operation, against the same boundary,
 * is refused the same way every time. Two calls are the same operation when
 * they name the same tool, target and refusal once spacing, quoting, a
 * leading ./ and trailing slashes are set aside, and the refusal's paths and
 * numbers are masked.
 *
 * A refusal for a missing capability is counted by the capability instead,
 * whatever the command: no spelling of a command gets a capability the turn
 * does not have. Such refusals are counted under the authorization they were
 * made under; a change of authorization starts the count again.
 */

#ifndef HARNESS_SAFEGUARDS_REFUSAL_BREAKER_H
#define HARNESS_SAFEGUARDS_REFUSAL_BREAKER_H

#include <common/sp.h>

class RefusalBreaker;

/**
 * @brief The operation a refusal is counted under.
 */

struct refusal_breaker_key {
	const char *name;   /**< tool */
	const char *target; /**< normalised command, path or pattern; or the capability asked for */
	const char *reason; /**< masked first line of the refusal; or the authorization */
};

/**
 * @brief Counts refusals by operation; trips at the limit of the same one.
 */

class RefusalBreaker {
public:
	int64_t limit;
	int64_t capability_limit;
	Map *counts;               /**< read with RefusalBreaker::count() */
	struct refusal_breaker_key *tripped; /**< operation that stopped the turn; NULL before */
	const char *refusal;                 /**< first line of the tripping refusal; "" before */

	/**
	 * @brief Refusals of one operation that stop a turn.
	 *
	 * Read once from SPEARKA_REFUSAL_REPEATS; 5 when the variable is unset.
	 *
	 * @return The limit; 0 with a pending error on failure.
	 * @exception ValueError when the variable is not an integer.
	 */

	static int64_t get_limit();

	/**
	 * @brief Refusals for one missing capability that stop a turn.
	 *
	 * Read once from SPEARKA_CAPABILITY_REFUSALS; 2 when the variable is unset.
	 *
	 * @return The limit; 0 with a pending error on failure.
	 * @exception ValueError when the variable is not an integer.
	 */

	static int64_t get_capability_limit();

	/**
	 * @brief The operation a refused call stands for.
	 *
	 * @param name       Tool called.
	 * @param arguments  The call's arguments; anything but a dict reads as none.
	 * @param result     The refusal the tool answered; NULL reads as "".
	 * @return The operation.
	 */

	static struct refusal_breaker_key *signature(const char *name, const sp_val *arguments,
						     const char *result);

	/**
	 * @brief The operation a capability refusal stands for.
	 *
	 * @param name           Tool called.
	 * @param result         The refusal the tool answered; NULL reads as "".
	 * @param authorization  What the call was authorized under: the session's
	 *                       mode and the turn's own limit. NULL is none.
	 * @return The operation; NULL, with no error, when the refusal is not for a
	 *         missing capability.
	 */

	static struct refusal_breaker_key *capability_signature(const char *name,
								const char *result,
								const sp_val *authorization);

	/**
	 * @brief Builds a breaker with nothing counted.
	 *
	 * @param limit             Refusals of one operation that trip it, at least
	 *                          1; RefusalBreaker::get_limit() by default.
	 * @param capability_limit  Refusals for one capability that trip it, at least
	 *                          1; RefusalBreaker::get_capability_limit() by default.
	 * @return The breaker.
	 */

	static RefusalBreaker *create(int64_t limit, int64_t capability_limit);

	/**
	 * @brief Records one tool call.
	 *
	 * A call that was not refused, and any call after the breaker tripped,
	 * counts nothing.
	 *
	 * @param name           Tool called.
	 * @param arguments      The call's arguments; anything but a dict reads as none.
	 * @param result         What the tool answered; NULL reads as "".
	 * @param refused        Whether the call was refused.
	 * @param authorization  What the call was authorized under; NULL by default.
	 * @return true once the breaker has tripped.
	 */

	bool observe(const char *name, const sp_val *arguments, const char *result, bool refused,
		     const sp_val *authorization);

	/**
	 * @brief How many refusals were counted under an operation.
	 *
	 * @param key   Operation; NULL counts nothing.
	 * @return The count, 0 for an operation never refused.
	 */

	int64_t count(const struct refusal_breaker_key *key) const;

	/**
	 * @brief What the turn says when it is stopped.
	 *
	 * @return The final answer; NULL with a pending error on failure.
	 * @exception TypeError when the breaker has not tripped.
	 */

	char *conclusion() const;
};

#endif
