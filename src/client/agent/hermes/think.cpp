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

#include <client/agent/hermes/think.h>

#include <common/sp_re.h>

static const char *const reasoning_tag_names[] = {
	"think", "thinking", "reasoning", "REASONING_SCRATCHPAD", "thought",
};

static const char *const tool_call_tag_names[] = {
	"tool_call", "tool_calls", "tool_result", "function_call", "function_calls",
};

#define REASONING_TAG_ALTERNATION "think|thinking|reasoning|REASONING_SCRATCHPAD|thought"

#define TOOL_CALL_TAG_ALTERNATION "tool_call|tool_calls|tool_result|function_call|function_calls"

/* A function tag with a name attribute, at the start of a line or after punctuation. */

#define NAMED_FUNCTION_BLOCK_PATTERN                    \
	"(?:(?<=^)|(?<=[\\n\\r.!?:]))[ \\t]*"           \
	"<function\\b[^>]*\\bname\\s*=[^>]*>"           \
	"(?:(?:(?!</function>).)*)</function>"

/* An opening reasoning tag at the start of the text or of a line, to the end. */

#define UNTERMINATED_REASONING_BLOCK_PATTERN \
	"(?:^|\\n)[ \\t]*<(?:" REASONING_TAG_ALTERNATION ")\\b[^>]*>.*$"

#define ORPHAN_REASONING_TAG_PATTERN "</?(?:" REASONING_TAG_ALTERNATION ")>\\s*"

#define STRAY_TOOL_CALL_CLOSER_PATTERN "</(?:" TOOL_CALL_TAG_ALTERNATION "|function)>\\s*"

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

const char *think_strip_think_blocks(const char *content)
{
	size_t i;

	if (sp_empty(content))
		return "";

	/*
	 * Closed pairs first, case ignored for every variant, so that a
	 * mixed-case tag does not reach the unterminated pass and take the
	 * rest of the content with it.
	 */

	for (i = 0; i < SP_ARRAY_LEN(reasoning_tag_names); i++) {
		content = Re::sub_p(sp_fmt("<%s>.*?</%s>", reasoning_tag_names[i],
					     reasoning_tag_names[i]),
				      SP_RE_S | SP_RE_I, "", content, 0);
		if (!content)
			return NULL;
	}

	for (i = 0; i < SP_ARRAY_LEN(tool_call_tag_names); i++) {
		content = Re::sub_p(sp_fmt("<%s\\b[^>]*>.*?</%s>", tool_call_tag_names[i],
					     tool_call_tag_names[i]),
				      SP_RE_S | SP_RE_I, "", content, 0);
		if (!content)
			return NULL;
	}

	content = Re::sub_p(NAMED_FUNCTION_BLOCK_PATTERN, SP_RE_S | SP_RE_I, "", content, 0);
	if (!content)
		return NULL;

	content = Re::sub_p(UNTERMINATED_REASONING_BLOCK_PATTERN, SP_RE_S | SP_RE_I, "", content,
			      0);
	if (!content)
		return NULL;

	content = Re::sub_p(ORPHAN_REASONING_TAG_PATTERN, SP_RE_I, "", content, 0);
	if (!content)
		return NULL;

	/*
	 * A bare or unterminated function tag stays: the tail of a truncated
	 * stream may still be worth showing.
	 */

	return Re::sub_p(STRAY_TOOL_CALL_CLOSER_PATTERN, SP_RE_I, "", content, 0);
}
