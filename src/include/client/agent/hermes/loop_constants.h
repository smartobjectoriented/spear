/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Copyright (c) 2025 Nous Research. MIT License: see THIRD_PARTY_NOTICES.md.
 *
 * Constants and predicates of Hermes Agent's conversation loop: the synthetic
 * continuation messages the loop sends to the model and the stall guard that
 * spots a reply ending on an announced next action.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent) at
 * commit 0cbc6e37 (v0.21.0), texts and behaviour unchanged, from its
 * agent/conversation_loop, agent/agent_runtime_helpers and
 * agent/context_compressor modules. Its intent-ack continuation for the
 * codex_responses mode is not carried: it never ran for an OpenAI-compatible
 * endpoint. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#ifndef AGENT_HERMES_LOOP_CONSTANTS_H
#define AGENT_HERMES_LOOP_CONSTANTS_H

#include <common/sp.h>

/** @brief User message sent after a response cut by the output length limit. */

#define LOOP_CONSTANTS_LENGTH_CONTINUATION_OUTPUT_LIMIT \
	"[System: Your previous response was truncated by the output length limit. Continue " \
	"exactly where you left off. Do not restart or repeat prior text. Finish the answer " \
	"directly.]"

/** @brief User message sent when tool calls were followed by an empty response. */

#define LOOP_CONSTANTS_EMPTY_TOOL_RESPONSE_NUDGE \
	"You just executed tool calls but returned an empty response. Please process the tool " \
	"results above and continue with the task."

/** @brief User message sent when a reply only announced what it would do next. */

#define LOOP_CONSTANTS_CODEX_ACK_CONTINUATION_NUDGE \
	"[System: Continue now. Execute the required tool calls and only send your final " \
	"answer after completing the task.]"

/** @brief User message sent when a turn stopped for a tool call it did not include. */

#define LOOP_CONSTANTS_DROPPED_TOOLCALL_NUDGE_CONTENT \
	"Your previous turn indicated a tool call but none was included. Do not narrate a plan " \
	"or restate intent — issue the actual tool call now to continue the task."

/** @brief Request for a final answer once the iteration budget is spent. */

#define LOOP_CONSTANTS_MAX_ITERATIONS_SUMMARY_REQUEST \
	"You've reached the maximum number of tool-calling iterations allowed. Please provide " \
	"a final response summarizing what you've found and accomplished so far, without " \
	"calling any more tools."

/**
 * @brief Tool result of a call whose arguments were not valid JSON.
 *
 * A printf format with one %s: the decoder's error message.
 */

#define LOOP_CONSTANTS_INVALID_JSON_RESULT \
	"Error: Invalid JSON arguments. %s. For tools with no required parameters, use an " \
	"empty object: {}. Please retry with valid JSON."

/** @brief Tool result of the valid calls that came with an invalid one. */

#define LOOP_CONSTANTS_INVALID_JSON_SIBLING_RESULT \
	"Skipped: other tool call in this response had invalid JSON."

/** @brief Final text of a turn whose response stayed truncated. */

#define LOOP_CONSTANTS_TRUNCATED_RESPONSE \
	"Response truncated due to output length limit"

/**
 * @brief Whether a text is a short reply ending on an announced next action.
 *
 * "Let me now ...", "I'll now ...", "Next, I ..." closing a reply of at most
 * 400 characters: the turn would end on a promise, with no tool call. The
 * loop then asks the model again instead of stopping.
 *
 * @param text  Visible content of the assistant's reply; may be NULL.
 * @return true when the reply has that shape.
 */

bool loop_constants_trailing_continue_intent(const char *text);

#endif
