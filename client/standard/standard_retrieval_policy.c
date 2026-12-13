/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a normative search ranks, and what is only kept: a unit is ranked for
 * what it carries (structure, a printed provision label, a statement), never
 * for how long it is.
 */

#include "standard/standard_retrieval_policy.h"

#include "sp.h"
#include "sp_re.h"

/**
 * @brief Gives the pattern of a printed provision label.
 *
 * The kinds are the ones a specification-style document numbers its
 * provisions with; no document is assumed to use all of them.
 *
 * @return The compiled pattern.
 */

static struct sp_re *labelled(void)
{
	return sp_re_compile(
		"\\b(?:Rule|Recommendation|Permission|Observation|Definition|Requirement)"
		"\\s+\\d+(?:\\.\\d+)*-\\d+",
		SP_RE_I);
}

const struct sp_set *standard_retrieval_policy_structured_content(void)
{
	static struct sp_set *content;

	if (!content)
		content = sp_set_of("TABLE", "TABLE_ROW", "TABLE_CELL", "CAPTION", "HEADING",
				    "FORMULA", "FIGURE", NULL);

	return content;
}

bool standard_retrieval_policy_carries_printed_identity(const char *text)
{
	return sp_re_search(labelled(), sp_or(text, "")) != NULL;
}

bool standard_retrieval_policy_carries_sentence(const char *text, int64_t minimum)
{
	return (int64_t)sp_split(sp_or(text, ""), NULL)->len >= minimum;
}

bool standard_retrieval_policy_retrievable(const char *text, const char *content_type,
					   bool has_structure, int64_t minimum)
{
	if (has_structure)
		return true;

	if (sp_set_has(standard_retrieval_policy_structured_content(),
		       sp_upper(sp_or(content_type, ""))))
		return true;

	if (standard_retrieval_policy_carries_printed_identity(text))
		return true;

	return standard_retrieval_policy_carries_sentence(text, minimum);
}
