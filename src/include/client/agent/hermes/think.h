/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Copyright (c) 2025 Nous Research. MIT License: see THIRD_PARTY_NOTICES.md.
 *
 * Removes the reasoning blocks and the tool-call markup a model leaves in its
 * visible content.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent) at
 * commit 0cbc6e37 (v0.21.0), strip_think_blocks and its patterns from the
 * agent/agent_runtime_helpers module, behaviour unchanged except that the
 * unused agent parameter is dropped. Hermes credits the tool-call block
 * patterns to openclaw/openclaw#67318. Copyright (c) 2025 Nous Research. MIT
 * License -- see THIRD_PARTY_NOTICES.md at the repository root.
 */

#ifndef AGENT_HERMES_THINK_H
#define AGENT_HERMES_THINK_H

#include <common/sp.h>

/**
 * @brief Returns only the visible text of an assistant's content.
 *
 * Removes, case ignored:
 * - closed reasoning blocks: think, thinking, reasoning,
 *   REASONING_SCRATCHPAD and thought tags;
 * - tool-call blocks emitted as text: tool_call, tool_calls, tool_result,
 *   function_call and function_calls tags, and a function tag carrying a
 *   name attribute when it starts a line or follows punctuation;
 * - an unterminated reasoning block opened at the start of the text or of a
 *   line, up to the end of the text;
 * - the orphan reasoning tags and tool-call closers left over.
 *
 * A bare or unterminated function tag is kept: the tail of a truncated
 * stream may still be worth showing.
 *
 * @param content  Content of the message; NULL reads as "".
 * @return The visible text, "" when nothing remains to strip from.
 */

const char *think_strip_think_blocks(const char *content);

/**
 * @brief The same for content that is not a plain string.
 *
 * Some providers return the content as a list of blocks or as a dict. A list
 * is flattened to the concatenation of its strings and of the "text" of its
 * dict blocks, the thinking, reasoning and redacted_thinking blocks being
 * dropped; a dict gives its "text", else its "content"; any other value is
 * converted to its string form.
 *
 * @param content  Content of the message, of any kind; None gives "".
 * @return The visible text.
 */

const char *think_strip_think_blocks_val(const sp_val *content);

#endif
