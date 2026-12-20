/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Stop a turn that keeps making the same successful call to no effect.
 *
 * Consecutive calls with the same tool, the same canonical arguments and a
 * byte-identical successful result are the same evidence several times. A
 * failed or refused call never counts here; pure observations and pollers
 * reset the count, as does a changed result.
 */

#include <client/agent/hermes/tool_guardrails.h>
#include <client/harness/safeguards/repeat_breaker.h>
#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>

/**
 * @brief Identical successful calls in a row that stop a turn.
 *
 * Read once from SPEARKA_SUCCESS_REPEATS; 4 when the variable is unset.
 *
 * @return The limit; 0 with a pending error on failure.
 * @exception ValueError when the variable is not an integer.
 */

int64_t RepeatBreaker::get_limit()
{
	static int64_t cached;
	static bool known;
	int64_t value;

	if (known)
		return cached;

	value = sp_to_int(sp_env_get("SPEARKA_SUCCESS_REPEATS", "4"));
	SP_PROPAGATE(0);
	cached = value;
	known = true;

	return value;
}

/**
 * @brief What one call is compared by.
 *
 * @param name       Tool called.
 * @param arguments  The call's arguments; anything but a dict reads as an
 *                   empty one.
 * @param result     What the tool answered.
 * @return The tool, the arguments as JSON with sorted keys, and the digest
 *         of the result.
 */

static struct repeat_breaker_key *key_of(const char *name, const sp_val *arguments,
					 const char *result)
{
	struct repeat_breaker_key *key = SP_NEW(struct repeat_breaker_key);

	if (!spv_is_dict(arguments))
		arguments = spv_dict();

	key->name = sp_or(name, "");
	key->arguments = sp_json_dumps_ex(arguments, SP_JSON_SORT_KEYS | SP_JSON_DEFAULT_STR, -1);
	key->digest = sp_sha256_hex(result ? result : "None");

	return key;
}

/**
 * @brief Builds a breaker with nothing counted.
 *
 * @param limit  Identical calls in a row that trip it, at least 2;
 *               RepeatBreaker::get_limit() by default.
 * @return The breaker.
 */

RepeatBreaker *RepeatBreaker::create(int64_t limit)
{
	RepeatBreaker *self = SP_NEW(RepeatBreaker);

	self->limit = limit > 2 ? limit : 2;
	self->last = NULL;
	self->count = 0;
	self->tripped = NULL;

	return self;
}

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

bool RepeatBreaker::observe(const char *name, const sp_val *arguments, const char *result, bool ok,
			    bool observation_only)
{
	struct repeat_breaker_key *key;
	bool same;

	if (this->tripped)
		return true;

	if (!ok || observation_only || sp_streq(name, "read_file") ||
	    sp_streq(name, "search_files") || tool_guardrails_is_stall_guard_repeatable(name)) {
		this->last = NULL;
		this->count = 0;

		return false;
	}

	key = key_of(name, arguments, result);
	same = this->last && sp_streq(key->name, this->last->name) &&
	       sp_streq(key->arguments, this->last->arguments) &&
	       sp_streq(key->digest, this->last->digest);
	this->count = same ? this->count + 1 : 1;
	this->last = key;

	if (this->count >= this->limit) {
		this->tripped = SP_NEW(struct repeat_breaker_tripped);
		this->tripped->name = key->name;
		this->tripped->arguments = key->arguments;
	}

	return this->tripped != NULL;
}

/**
 * @brief What the turn says when it is stopped.
 *
 * @return The final answer; NULL with a pending error on failure.
 * @exception TypeError when the breaker has not tripped.
 */

char *RepeatBreaker::conclusion() const
{
	if (!this->tripped)
		return static_cast<char*>(sp_raise(&TypeError, "cannot unpack non-iterable NoneType object"));

	return sp_fmt("I stopped: the same %s call (%s) succeeded "
		      "%lld times in a row with an identical result, so repeating it "
		      "changed nothing. This is a safety stop, not a claim that the task is "
		      "done; the changes made before this point, if any, are listed above.",
		      this->tripped->name, sp_cpslice(this->tripped->arguments, 0, 160),
		      (long long)this->count);
}
