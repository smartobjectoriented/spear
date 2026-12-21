/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Stop a turn that keeps making the same successful call to no effect.
 *
 * Consecutive calls with the same tool, the same canonical arguments and a
 * byte-identical successful result are the same evidence several times: the
 * turn is stopped, truthfully, as `repeated_success_loop`. A failed or
 * refused call never counts here (the refusal breaker owns those); pure
 * observations and pollers reset the count, as does a changed result.
 */

#ifndef HARNESS_SAFEGUARDS_REPEAT_BREAKER_H
#define HARNESS_SAFEGUARDS_REPEAT_BREAKER_H

#include <common/sp.h>

class RepeatBreaker;

/**
 * @brief The reason a turn stopped by this breaker is recorded under.
 */

#define REPEAT_BREAKER_REASON "repeated_success_loop"

/**
 * @brief One successful call, as compared with the next.
 */

struct repeat_breaker_key {
	const char *name;      /**< tool */
	const char *arguments; /**< the arguments as canonical JSON, keys sorted */
	const char *digest;    /**< hexadecimal SHA-256 of the result */
};

/**
 * @brief The call that stopped a turn.
 */

struct repeat_breaker_tripped {
	const char *name;      /**< tool */
	const char *arguments; /**< the arguments as canonical JSON, keys sorted */
};

/**
 * @brief Counts consecutive identical successful calls; trips at the limit.
 */

class RepeatBreaker {
public:
	int64_t limit;
	struct repeat_breaker_key *last;        /**< previous counted call; NULL when none */
	int64_t count;                          /**< length of the current run */
	struct repeat_breaker_tripped *tripped; /**< NULL until the breaker trips */

	/**
	 * @brief Identical successful calls in a row that stop a turn.
	 *
	 * Read once from SPEARKA_SUCCESS_REPEATS; 4 when the variable is unset.
	 *
	 * @return The limit; 0 with a pending error on failure.
	 * @exception ValueError when the variable is not an integer.
	 */

	static int64_t get_limit();

	/**
	 * @brief Builds a breaker with nothing counted.
	 *
	 * @param limit  Identical calls in a row that trip it, at least 2;
	 *               RepeatBreaker::get_limit() by default.
	 * @return The breaker.
	 */

	static RepeatBreaker *create(int64_t limit);

	/**
	 * @brief Records one tool call.
	 *
	 * A failed call, a pure observation, a read or a search, and a tool the
	 * stall guard lets repeat all end the current run.
	 *
	 * @param name              Tool called.
	 * @param arguments         The call's arguments; anything but a dict reads
	 *                          as an empty one.
	 * @param result            What the tool answered.
	 * @param ok                Whether the call succeeded and was not refused.
	 * @param observation_only  Whether the call only observed; false by default.
	 * @return true once the breaker has tripped.
	 */

	bool observe(const char *name, const sp_val *arguments, const char *result, bool ok,
		     bool observation_only);

	/**
	 * @brief What the turn says when it is stopped.
	 *
	 * @return The final answer; NULL with a pending error on failure.
	 * @exception TypeError when the breaker has not tripped.
	 */

	char *conclusion() const;
};

#endif
