/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One deterministic search when an empty structure registry ends the search.
 * See evidence_recovery.h.
 */

#include <client/evidence/evidence_recovery.h>

#include <client/evidence/evidence_bootstrap.h>

/**
 * @brief Gives the two tools that reach normative text.
 *
 * A turn that used either of them after the empty result went looking on its
 * own and needs nothing from here.
 *
 * @return "standard.search" and "standard.fetch"; shared, never modified.
 */

const Strv *evidence_recovery_prose_tools(void)
{
	static Strv *tools;

	if (!tools)
		tools = Strv::of("standard.search", "standard.fetch", NULL);

	return tools;
}

/**
 * @brief Gives the origins of injected calls.
 *
 * Only what the model asked for itself counts towards the trigger, so neither
 * policy can recover the other's turn.
 *
 * @return EVIDENCE_RECOVERY_EMPTY_STRUCTURE_RECOVERY,
 *         EVIDENCE_RECOVERY_ZERO_TOOL_BOOTSTRAP, "BOOTSTRAP" and "RECOVERY";
 *         shared, never modified.
 */

const Strv *evidence_recovery_injected(void)
{
	static Strv *origins;

	if (!origins)
		origins = Strv::of(EVIDENCE_RECOVERY_EMPTY_STRUCTURE_RECOVERY,
				     EVIDENCE_RECOVERY_ZERO_TOOL_BOOTSTRAP, "BOOTSTRAP", "RECOVERY",
				     NULL);

	return origins;
}

/**
 * @brief Tells whether a standard.get_structure result offers no usable structure.
 *
 * A named structure that is merely misspelled is not an empty registry: the
 * payload still lists the identifiers that do exist.
 *
 * @param payload  The tool's result; anything but a dict is not empty.
 * @return true for a zero structure count, a counted result with no structure,
 *         or a STRUCTURE_NOT_FOUND error that lists no valid identifier.
 */

bool evidence_recovery_is_empty_structure(const sp_val *payload)
{
	const sp_val *error;

	if (!spv_is_dict(payload))
		return false;

	error = spv_get(payload, "error");

	if (sp_streq(spv_as_str(error), "STRUCTURE_NOT_FOUND")) {
		/*
		 * A named structure that is merely misspelled is not an empty
		 * registry; the payload still lists the identifiers that do
		 * exist.
		 */

		return !spv_truthy(spv_get(spv_get(payload, "recovery"), "valid_definition_ids"));
	}

	if (spv_truthy(error))
		return false;

	if (spv_eq(spv_get(payload, "structure_count"), spv_int(0)))
		return true;

	return spv_has(payload, "structure_count") && !spv_truthy(spv_get(payload, "structures"));
}

/**
 * @brief Tells whether the model asked for a call itself.
 *
 * @param call  A call dict with an "origin".
 * @return false for a call one of the injection policies made.
 */

static bool model_issued(const sp_val *call)
{
	return !evidence_recovery_injected()->contains(
				 spv_str_or(spv_get(call, "origin"), ""));
}

/**
 * @brief Gives the index of the last empty structure result the model asked for itself.
 *
 * @param calls  List of call dicts with "tool", "origin" and "empty_structure";
 *               NULL reads as empty.
 * @return The index as an int value; NULL when there is none.
 */

sp_val *evidence_recovery_last_empty_structure(const sp_val *calls)
{
	sp_val *found = NULL;
	int64_t index = 0;
	sp_val *call;

	SPV_LIST_FOREACH(calls, call) {
		const char *tool = spv_str_or(spv_get(call, "tool"), "");

		if (sp_streq(tool, EVIDENCE_RECOVERY_STRUCTURE_TOOL) &&
		    model_issued(call) && spv_truthy(spv_get(call, "empty_structure")))
			found = spv_int(index);

		index++;
	}

	return found;
}

/**
 * @brief Tells whether the one recovery search has to be made now.
 *
 * Exactly the situation this policy exists for: a bound turn about to answer
 * with words, whose last own structure lookup came back empty and was not
 * followed by a search or a fetch.
 *
 * @param question       The user's question.
 * @param calls          List of call dicts made so far this turn.
 * @param bound          Whether a standard is bound; true by default.
 * @param already_fired  Whether the recovery already ran this turn; false by default.
 * @param answer         The answer about to leave; NULL reads as "".
 * @return true when the search should be injected.
 */

bool evidence_recovery_should_recover(const char *question, const sp_val *calls, bool bound,
				      bool already_fired, const char *answer)
{
	const Strv *prose = evidence_recovery_prose_tools();
	int64_t position = 0;
	sp_val *index, *call;

	if (already_fired || !bound)
		return false;

	/*
	 * An empty answer is a different fault, and the same one the bootstrap
	 * declines to paper over.
	 */

	if (sp_empty(sp_strip(answer)))
		return false;

	index = evidence_recovery_last_empty_structure(calls);

	if (!index)
		return false;

	SPV_LIST_FOREACH(calls, call) {
		if (position++ > spv_as_int(index, 0) &&
		    prose->contains(spv_str_or(spv_get(call, "tool"), "")))
			return false;
	}

	return evidence_bootstrap_is_normative_turn(question, bound);
}

/**
 * @brief Gives the search to make: the question as the user wrote it.
 *
 * Nothing rewrites it, and nothing invents an identifier for it.
 *
 * @param question   The user's question; NULL reads as "".
 * @param tool       Receives "standard.search".
 * @param arguments  Receives the arguments dict {"query": ...}.
 */

void evidence_recovery_route(const char *question, const char **tool, sp_val **arguments)
{
	*tool = "standard.search";
	*arguments = spv_dict_of("query", spv_str(sp_strip(question)), NULL);
}
