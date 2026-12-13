/* SPDX-License-Identifier: MIT */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * agent/tool_result_classification.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Shared helpers that classify tool result payloads.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its agent/tool_result_classification module at commit 0cbc6e37 (v0.21.0),
 * behaviour unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#include "agent/hermes/tool_result_classification.h"

const struct sp_set *tool_result_classification_file_mutating_tool_names(void)
{
	static struct sp_set *names;

	if (!names)
		names = sp_set_of("write_file", "patch", NULL);

	return names;
}

const struct sp_set *tool_result_classification_no_effect_tool_names(void)
{
	static struct sp_set *names;

	if (!names)
		names = sp_set_of("read_file", "search_files", "session_search", "skill_view",
				  "skills_list", "web_extract", "web_search", "vision_analyze",
				  "browser_snapshot", "browser_get_images", "browser_console",
				  "read_terminal", NULL);

	return names;
}

bool tool_result_classification_tool_may_have_side_effect(const char *tool_name)
{
	return !sp_set_has(tool_result_classification_no_effect_tool_names(), tool_name);
}

bool tool_result_classification_file_mutation_result_landed(const char *tool_name,
							     const char *result)
{
	sp_val *data;

	if (!sp_set_has(tool_result_classification_file_mutating_tool_names(), tool_name) ||
	    !result)
		return false;

	data = sp_json_loads(sp_strip(result));
	if (sp_err()) {
		if (!sp_err_is(&Exception))
			return false;

		sp_err_clear();

		return false;
	}

	if (!spv_is_dict(data) || spv_truthy(spv_get(data, "error")))
		return false;

	if (sp_streq(tool_name, "write_file"))
		return spv_has(data, "bytes_written");

	if (sp_streq(tool_name, "patch"))
		return spv_is_bool(spv_get(data, "success")) && spv_get(data, "success")->u.b;

	return false;
}
