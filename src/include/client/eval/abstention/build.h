/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Turns the authored items into trainer records, and samples real rejections.
 *
 * The prompt of a preference example is the whole model-visible context up to
 * the point of decision: system, question, the tool calls that were made and
 * what they returned. The two sides differ only in the final assistant
 * message, so nothing here teaches the model to navigate differently.
 */

#ifndef EVAL_ABSTENTION_BUILD_H
#define EVAL_ABSTENTION_BUILD_H

#include <common/sp.h>

#define BUILD_ENDPOINT "http://127.0.0.1:8082/v1/chat/completions"
#define BUILD_MODEL "qwen4"
#define BUILD_MAX_ROUNDS 5

/**
 * @brief The system prompt these runs are measured against.
 *
 * The file named by SPEAR_EVAL_SYSTEM_PROMPT when that variable is set,
 * otherwise the platform's generic prompt. Resolved on first use and kept.
 *
 * @return The prompt; NULL with a pending error on failure.
 * @exception OSError when the configured file cannot be read.
 */

const char *build_system(void);

/**
 * @brief The sampling parameters sent with every request.
 *
 * @return Dict with "temperature", "top_p", "top_k", "seed" and "max_tokens".
 */

sp_val *build_inference(void);

/**
 * @brief The four normative tools as the model is shown them, from their specs.
 *
 * Read from the live registry so the training context cannot drift away from
 * the serving one; no store is touched.
 *
 * @return List of function tool definitions, sorted by tool name.
 */

sp_val *build_tool_view(void);

/**
 * @brief Builds system, question, and the evidence as it would have arrived.
 *
 * @param item  One authored pair: dict with "pair_id", "user" and "evidence".
 * @return List of chat messages; NULL with a pending error on failure.
 * @exception KeyError when the item or one of its evidence steps lacks a key.
 * @exception OSError when the system prompt cannot be read.
 */

sp_val *build_prompt_messages(const sp_val *item);

/**
 * @brief Lets the scenario answer follow-up calls until the model settles.
 *
 * The extra turns become part of the example's prompt: the decision being
 * trained is the one taken after looking has stopped paying.
 *
 * @param item      The authored pair whose evidence answers the calls.
 * @param messages  Prompt to start from; it is copied, not extended.
 * @param tools     Tool definitions, from build_tool_view().
 * @param answer    Receives the settled answer, "" when the rounds ran out.
 * @param rounds    Receives the number of extra rounds, BUILD_MAX_ROUNDS when they ran out.
 * @return The messages including the extra turns; NULL with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or answers with an error status.
 * @exception JSONDecodeError when the response is not JSON.
 * @exception KeyError when the response or a tool call lacks an expected key.
 */

sp_val *build_converse(const sp_val *item, const sp_val *messages, const sp_val *tools,
		       const char **answer, int64_t *rounds);

/**
 * @brief Samples one completion for a prompt.
 *
 * @param messages  The prompt.
 * @param tools     Tool definitions, from build_tool_view().
 * @param timeout   Seconds to wait for the response; 0 means 300.
 * @param calls     Receives the names of the tools the model called, empty when it answered.
 * @return The answer text, or NULL without a pending error when the model called
 *         tools instead; NULL with a pending error on failure (test sp_err()).
 * @exception OSError when the endpoint cannot be reached or answers with an error status.
 * @exception JSONDecodeError when the response is not JSON.
 * @exception KeyError when the response lacks an expected key.
 */

const char *build_sample(const sp_val *messages, const sp_val *tools, double timeout,
			 Strv **calls);

/**
 * @brief Samples every authored pair and writes synthetic_samples.json after each one.
 *
 * @param argc  Number of arguments; none is read.
 * @param argv  Arguments.
 * @return The process exit code.
 */

int build_main(int argc, char **argv);

#endif
