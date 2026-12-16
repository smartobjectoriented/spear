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

#ifndef AGENT_HERMES_TOOL_RESULT_CLASSIFICATION_H
#define AGENT_HERMES_TOOL_RESULT_CLASSIFICATION_H

#include <common/sp.h>

/**
 * @brief The tools that write files: "write_file" and "patch".
 *
 * @return The set, which must not be modified.
 */

const Set *tool_result_classification_file_mutating_tool_names(void);

/**
 * @brief The tools whose interrupted execution is safe to discard.
 *
 * They can change neither external state nor the session. A tool that is not
 * listed, plugin and MCP tools included, is taken to have effects.
 *
 * @return The set, which must not be modified.
 */

const Set *tool_result_classification_no_effect_tool_names(void);

/**
 * @brief Whether a tool may have changed something.
 *
 * @param tool_name  Name of the tool.
 * @return false only for the tools of
 *         tool_result_classification_no_effect_tool_names().
 */

bool tool_result_classification_tool_may_have_side_effect(const char *tool_name);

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
							     const char *result);

#endif
