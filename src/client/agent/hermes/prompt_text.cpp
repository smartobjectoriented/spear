/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent)
 * at commit 0cbc6e37 (v0.21.0).
 * Copyright (c) 2025 Nous Research. MIT License: see THIRD_PARTY_NOTICES.md.
 *
 * System-prompt text of Hermes Agent; the texts themselves are in the header.
 *
 * Taken from Hermes Agent (https://github.com/NousResearch/hermes-agent) at
 * commit 0cbc6e37 (v0.21.0), the function execution_guidance_text of its
 * agent/prompt_builder module, behaviour unchanged. Copyright (c) 2025 Nous
 * Research. MIT License -- see THIRD_PARTY_NOTICES.md at the repository root.
 */

#include <client/agent/hermes/prompt_text.h>

/**
 * @brief Renders PROMPT_TEXT_OPENAI_MODEL_EXECUTION_GUIDANCE for a toolset.
 *
 * On a session without web tools the block's references to web_search would
 * dangle: its "current facts" line is dropped and web_search leaves the list
 * of lookup tools. The toolset is fixed for a session, so the text is stable.
 *
 * @param valid_tool_names  Names of the session's tools; NULL leaves the
 *                          block as it is.
 * @return The guidance text.
 */

const char *prompt_text_execution_guidance_text(const Set *valid_tool_names)
{
	const char *text = PROMPT_TEXT_OPENAI_MODEL_EXECUTION_GUIDANCE;

	if (valid_tool_names && !Set::has(valid_tool_names, "web_search")) {
		text = sp_replace(text,
				  "- Current facts (weather, news, versions) → use web_search\n",
				  "");
		text = sp_replace(text, "(search_files, web_search, read_file, etc.)",
				  "(search_files, read_file, etc.)");
	}

	return text;
}
