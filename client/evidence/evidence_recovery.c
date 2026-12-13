/* SPDX-License-Identifier: Apache-2.0 */
/*
 * One deterministic search when an empty structure registry ends the search.
 * See evidence_recovery.h.
 */

#include "evidence/evidence_recovery.h"

#include "evidence/evidence_bootstrap.h"

const struct sp_strv *evidence_recovery_prose_tools(void)
{
	static struct sp_strv *tools;

	if (!tools)
		tools = sp_strv_of("standard.search", "standard.fetch", NULL);

	return tools;
}

const struct sp_strv *evidence_recovery_injected(void)
{
	static struct sp_strv *origins;

	if (!origins)
		origins = sp_strv_of(EVIDENCE_RECOVERY_EMPTY_STRUCTURE_RECOVERY,
				     EVIDENCE_RECOVERY_ZERO_TOOL_BOOTSTRAP, "BOOTSTRAP", "RECOVERY",
				     NULL);

	return origins;
}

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
	return !sp_strv_contains(evidence_recovery_injected(),
				 spv_str_or(spv_get(call, "origin"), ""));
}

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

bool evidence_recovery_should_recover(const char *question, const sp_val *calls, bool bound,
				      bool already_fired, const char *answer)
{
	const struct sp_strv *prose = evidence_recovery_prose_tools();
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
		    sp_strv_contains(prose, spv_str_or(spv_get(call, "tool"), "")))
			return false;
	}

	return evidence_bootstrap_is_normative_turn(question, bound);
}

void evidence_recovery_route(const char *question, const char **tool, sp_val **arguments)
{
	*tool = "standard.search";
	*arguments = spv_dict_of("query", spv_str(sp_strip(question)), NULL);
}
