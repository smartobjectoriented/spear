/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The coding core's system prompt, assembled as Hermes Agent assembles it.
 *
 * Hermes' agent/system_prompt (0cbc6e37) builds one system message for a Qwen
 * model on a coding workspace in this order: identity; task completion;
 * parallel tool calls; tool-use enforcement and execution guidance;
 * environment hints; the coding block with its edit-format line and workspace
 * snapshot; the local interpreter toolchain line; context files; the
 * conversation/model lines. The text comes from agent/hermes/prompt_text.
 *
 * Deviations, each because the part does not exist in SPEARKA: the identity's
 * first sentence names SPEARKA instead of Hermes Agent and its documentation
 * pointer is omitted; the memory, skills, steering, profile and platform
 * paragraphs are omitted. SPEARKA's project rules take the place of Hermes'
 * context files, under Hermes' heading.
 */

#ifndef AGENT_PROMPT_H
#define AGENT_PROMPT_H

#include <common/sp.h>
#include <common/sp_time.h>

/**
 * @brief Optional arguments of prompt_build().
 */

struct prompt_build_opts {
	const char *project_rules;      /**< The project's context files; NULL = none. */
	const char *retrieved_context;  /**< Search results given as leads; NULL = none. */
	const char *reasoning_guidance; /**< Experimental guidance; NULL = none. */
	const Datetime *now;  /**< Start of the conversation; NULL = now, local. */
};

/**
 * @brief Hermes' default identity, naming SPEARKA as the agent.
 *
 * @return The paragraph, shared and never modified.
 */

const char *prompt_identity(void);

/**
 * @brief The coding guidance and its edit-format line, as rendered for Qwen.
 *
 * The advice to track work with `todo_list` is dropped when that tool is
 * not offered.
 *
 * @param tool_names  Names of the tools offered; NULL reads as none.
 * @return The block.
 */

char *prompt_coding_block(const Strv *tool_names);

/**
 * @brief The one system message of a coding turn.
 *
 * Blank parts are left out and the others, stripped, are joined by an empty
 * line. The web evidence section is present only when "search_internet" is
 * offered.
 *
 * @param cwd         Working directory of the session.
 * @param tool_names  Names of the tools offered; NULL reads as none.
 * @param model       Model name written on the last line.
 * @param opts        Optional arguments; NULL = defaults.
 * @return The system message.
 */

char *prompt_build(const char *cwd, const Strv *tool_names, const char *model,
		   const struct prompt_build_opts *opts);

#endif
