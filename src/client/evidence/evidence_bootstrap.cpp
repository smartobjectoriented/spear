/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One deterministic evidence call when a bound question is about to be
 * answered with no evidence at all. See evidence_bootstrap.h.
 */

#include <client/evidence/evidence_bootstrap.h>

#include <common/sp_re.h>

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

/**
 * @brief Gives the four normative tools.
 *
 * @return "standard.search", "standard.fetch", "standard.get_structure" and
 *         "standard.cite", in that order; shared, never modified.
 */

const Strv *evidence_bootstrap_standard_tools(void)
{
	static Strv *tools;

	if (!tools)
		tools = Strv::of("standard.search", "standard.fetch", "standard.get_structure",
				   "standard.cite", NULL);

	return tools;
}

/**
 * @brief Tells whether this turn asks for something the bound standard would settle.
 *
 * A bound turn does, by construction. The vocabulary test only serves callers
 * that ask about a turn without a binding in force.
 *
 * @param question  The user's question; NULL reads as "".
 * @param bound     Whether a standard is bound for the turn; true by default.
 * @return true when bound, else whether the question uses a normative word.
 */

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
		if (Re::search_p(sp_fmt("\\b%s\\b", normative_words[i]), 0, lowered))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether any recorded call used a normative tool.
 *
 * @param calls  List of call dicts, each with a "tool" key; NULL reads as empty.
 * @return true when one of them names a tool of evidence_bootstrap_standard_tools().
 */

bool evidence_bootstrap_used_standard_tools(const sp_val *calls)
{
	const Strv *tools = evidence_bootstrap_standard_tools();
	sp_val *call;

	SPV_LIST_FOREACH(calls, call) {
		if (tools->contains(spv_str_or(spv_get(call, "tool"), "")))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether the one bootstrap call has to be made now.
 *
 * Exactly the situation this policy exists for: a bound turn about to answer
 * with words and without having used a normative tool. An empty answer is a
 * different fault and is left alone.
 *
 * @param question       The user's question.
 * @param calls          List of call dicts made so far this turn.
 * @param bound          Whether a standard is bound; true by default.
 * @param already_fired  Whether the bootstrap already ran this turn; false by default.
 * @param answer         The answer about to leave; NULL reads as "".
 * @return true when the call should be injected.
 */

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

/**
 * @brief Gives the one call to make, from the user's own words.
 *
 * An explicit structure identifier goes to standard.get_structure; anything
 * else goes to standard.search with the original query, unmodified.
 *
 * @param question   The user's question; NULL reads as "".
 * @param tool       Receives the tool name.
 * @param arguments  Receives the arguments dict: {"definition_id": ...} or
 *                   {"query": ...}.
 */

void evidence_bootstrap_route(const char *question, const char **tool, sp_val **arguments)
{
	Match *found = Re::search_p(STRUCTURE_ID, 0, question);

	if (found) {
		*tool = "standard.get_structure";
		*arguments = spv_dict_of("definition_id", spv_str(Match::group(found, 0)), NULL);

		return;
	}

	*tool = "standard.search";
	*arguments = spv_dict_of("query", spv_str(sp_strip(question)), NULL);
}
