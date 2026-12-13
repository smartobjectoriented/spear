/* SPDX-License-Identifier: Apache-2.0 */
/*
 * One deterministic evidence call when a bound question is about to be
 * answered with no evidence at all. See evidence_bootstrap.h.
 */

#include "evidence/evidence_bootstrap.h"

#include "sp_re.h"

/* The identifier forms standard.get_structure resolves directly. */

#define STRUCTURE_ID "\\b(?:bfd|fld|pkg|vgr|bit)-[0-9a-f]{8,}\\b"

/*
 * What is left of a vocabulary test. The binding is decided per turn before
 * this module runs, and every standard has its own nouns, so a list here can
 * only ever be narrower than that decision. The words survive only for
 * callers that ask about a turn without a binding in force.
 */

static const char *const normative_words[] = {
	"bit", "bits", "word", "octet", "offset", "field", "fields",
	"structure", "struct", "layout", "range", "width", "encoding",
	"enum", "reserved", "register", "packet", "record", "standard",
	"revision", "rule", "section", "normative",
};

const struct sp_strv *evidence_bootstrap_standard_tools(void)
{
	static struct sp_strv *tools;

	if (!tools)
		tools = sp_strv_of("standard.search", "standard.fetch", "standard.get_structure",
				   "standard.cite", NULL);

	return tools;
}

bool evidence_bootstrap_is_normative_turn(const char *question, bool bound)
{
	const char *lowered;
	size_t i;

	if (bound)
		return true;

	lowered = sp_lower(question);

	if (sp_empty(sp_strip(lowered)))
		return false;

	for (i = 0; i < SP_ARRAY_LEN(normative_words); i++) {
		if (sp_re_search_p(sp_fmt("\\b%s\\b", normative_words[i]), 0, lowered))
			return true;
	}

	return false;
}

bool evidence_bootstrap_used_standard_tools(const sp_val *calls)
{
	const struct sp_strv *tools = evidence_bootstrap_standard_tools();
	sp_val *call;

	SPV_LIST_FOREACH(calls, call) {
		if (sp_strv_contains(tools, spv_str_or(spv_get(call, "tool"), "")))
			return true;
	}

	return false;
}

bool evidence_bootstrap_should_bootstrap(const char *question, const sp_val *calls, bool bound,
					 bool already_fired, const char *answer)
{
	if (already_fired || !bound)
		return false;

	if (evidence_bootstrap_used_standard_tools(calls))
		return false;

	/*
	 * An empty answer is a different fault; the model produced nothing to
	 * stand behind, and inventing evidence for it would hide that.
	 */

	if (sp_empty(sp_strip(answer)))
		return false;

	return evidence_bootstrap_is_normative_turn(question, bound);
}

void evidence_bootstrap_route(const char *question, const char **tool, sp_val **arguments)
{
	struct sp_match *found = sp_re_search_p(STRUCTURE_ID, 0, question);

	if (found) {
		*tool = "standard.get_structure";
		*arguments = spv_dict_of("definition_id", spv_str(sp_match_group(found, 0)), NULL);

		return;
	}

	*tool = "standard.search";
	*arguments = spv_dict_of("query", spv_str(sp_strip(question)), NULL);
}
