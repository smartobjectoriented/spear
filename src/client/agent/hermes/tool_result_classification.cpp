/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

#include <client/agent/hermes/tool_result_classification.h>

/**
 * @brief The tools that write files: "write_file" and "patch".
 *
 * @return The set, which must not be modified.
 */

const Set *tool_result_classification_file_mutating_tool_names(void)
{
	static Set *names;

	if (!names)
		names = Set::of("write_file", "patch", NULL);

	return names;
}

/**
 * @brief Whether the result of a file mutation proves that the write landed.
 *
 * The result must be a JSON object without a truthy "error"; write_file must
 * then report "bytes_written" and patch a "success" that is true.
 *
 * @param tool_name  Name of the tool that ran.
 * @param result     Its result text; NULL when it is not a string.
 * @return true when the file was written; false for any other tool.
 */

bool tool_result_classification_file_mutation_result_landed(const char *tool_name,
							     const char *result)
{
	sp_val *data;

	if (!Set::has(tool_result_classification_file_mutating_tool_names(), tool_name) ||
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
