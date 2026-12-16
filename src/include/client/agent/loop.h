/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The coding core's conversation loop, after Hermes Agent's.
 *
 * Hermes' agent/conversation_loop (0cbc6e37), for a chat-completions endpoint
 * with the CLI defaults, does per iteration:
 *
 * - send the history (contents stripped, tool-call arguments serialised
 *   again compact with sorted keys) with the tools and max_tokens;
 * - a text-only reply cut by the output limit: keep it, ask to continue;
 * - a tool-call reply cut by the output limit: drop it, ask again, then give
 *   up with "Response truncated ...";
 * - finish_reason "tool_calls" with no calls: the dropped-tool-call nudge;
 * - invalid tool-call JSON: ask again silently, then answer each call with
 *   the invalid-JSON message;
 * - tool calls: drop exact duplicates in the batch, keep the assistant turn,
 *   run each call through the guardrails and the dispatcher, append one tool
 *   message per call (role, name, tool_call_id, content);
 * - no tool calls: the empty-after-tools nudge (once), the trailing-intent
 *   stall guard, else the reply, think-stripped, is the answer.
 *
 * Deviations: calls run sequentially (Hermes runs independent read-only
 * calls concurrently; the results and their order are the same); there is no
 * context compression (the loop stops at Hermes' compression point instead
 * and asks for a summary); tool results are not spilled to disk (every tool
 * here caps its own output well below Hermes' threshold).
 */

#ifndef AGENT_LOOP_H
#define AGENT_LOOP_H

#include <common/sp.h>

class CoreResult;
class Host;
class RawTurn;
class ToolRecord;

/**
 * @brief Sends one request to the model.
 *
 * @param ctx         Context given with the callback.
 * @param messages    List of the messages to send, in wire form.
 * @param tools       List of tool definitions; empty for a summary request.
 * @param max_tokens  Output limit of the reply.
 * @return The completion as the wire returned it (models/model_backend.h);
 *         NULL with a pending error, which ends the turn.
 */

typedef RawTurn *(*loop_model_fn)(void *ctx, sp_val *messages, sp_val *tools,
					  int64_t max_tokens);

/**
 * @brief Told before each model request.
 *
 * @param ctx        Context given with the callback.
 * @param iteration  Number of the request, from 1.
 */

typedef void (*loop_on_model_fn)(void *ctx, int64_t iteration);

/**
 * @brief Told before each tool call that is dispatched.
 *
 * @param ctx        Context given with the callback.
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments.
 */

typedef void (*loop_on_tool_fn)(void *ctx, const char *name, sp_val *arguments);

/**
 * @brief Runtime guidance to append to one tool result.
 *
 * Guidance is not a tool observation: the record stays as it is.
 *
 * @param ctx     Context given with the callback.
 * @param record  Record of the call just made.
 * @return The note, or NULL for none.
 */

typedef const char *(*loop_advisory_fn)(void *ctx, ToolRecord *record);

/**
 * @brief Whether the turn must stop now.
 *
 * @param ctx  Context given with the callback.
 * @return true to stop before the next request or the next call.
 */

typedef bool (*loop_cancelled_fn)(void *ctx);

/** @brief Output tokens reserved per request: the custom provider profile's default. */

#define LOOP_MAX_TOKENS 65536

/** @brief Times a text reply cut by the output limit is asked to continue. */

#define LOOP_LENGTH_CONTINUATIONS 4

/** @brief Times a tool-call reply cut by the output limit is asked again. */

#define LOOP_TRUNCATED_CALL_RETRIES 4

/** @brief Nudges after a "tool_calls" finish that carried no call. */

#define LOOP_DROPPED_CALL_NUDGES 3

/** @brief Silent retries of a reply whose tool-call arguments are not JSON. */

#define LOOP_INVALID_JSON_RETRIES 2

/** @brief Nudges after a reply that ends on an intent instead of an action. */

#define LOOP_CONTINUE_NUDGES 2

/**
 * @brief What one user turn came to.
 */

class CoreResult {
public:
	const char *final;      /**< The answer; "" when the turn produced none. */
	sp_val *messages;       /**< The whole conversation, system message first. */
	Vec *records; /**< `ToolRecord *`, one per call made. */

	/**
	 * Why the loop stopped: "completed", "iterations", "tool_budget",
	 * "context", "halted", "truncated", "model_error" or "cancelled".
	 */

	const char *stop;
	int64_t iterations; /**< Model requests made, the summary request excepted. */
	const char *error;  /**< The model's error when stop is "model_error", else NULL. */

	/**
	 * @brief Builds a result for a conversation that has not stopped yet.
	 *
	 * @param final     The answer so far; NULL reads as "".
	 * @param messages  List of the conversation's messages, kept by reference.
	 * @return A result with no record, stop "completed", no iteration, no error.
	 */

	static CoreResult *create(const char *final, sp_val *messages);
};

/**
 * @brief The arguments of loop_run().
 *
 * model, host, system, request, tool_definitions, max_iterations,
 * max_tool_calls and context_window are required; a zeroed member is the
 * default of the others. A callback may leave an error pending, which ends
 * the turn.
 */

struct loop_run_opts {
	loop_model_fn model;      /**< Sends a request to the model. */
	void *model_ctx;          /**< Context of model. */
	Host *host;        /**< Control plane every call crosses. */
	const char *system;       /**< The system message. */
	const sp_val *history;    /**< List of earlier {"role", "content"} turns; NULL = none. */
	const char *request;      /**< The user's message. */
	sp_val *tool_definitions; /**< List of {"type", "function"} tools offered. */
	int64_t max_iterations;   /**< Model requests allowed before a summary is asked. */
	int64_t max_tool_calls;   /**< Tool calls allowed before a summary is asked. */

	/**
	 * Context window of the model, in tokens. The loop asks for a summary
	 * once a prompt reaches half of what max_tokens leaves; 0 disables it.
	 */

	int64_t context_window;
	int64_t max_tokens;          /**< Output limit per request; 0 = LOOP_MAX_TOKENS. */
	loop_on_model_fn on_model;   /**< Optional. */
	void *on_model_ctx;          /**< Context of on_model. */
	loop_on_tool_fn on_tool;     /**< Optional. */
	void *on_tool_ctx;           /**< Context of on_tool. */
	loop_advisory_fn advisory;   /**< Optional. */
	void *advisory_ctx;          /**< Context of advisory. */
	loop_cancelled_fn cancelled; /**< Optional; NULL = never cancelled. */
	void *cancelled_ctx;         /**< Context of cancelled. */
};

/**
 * @brief Runs one user turn to its answer.
 *
 * The tool surface is checked before the first request. Every tool call is
 * recorded, the ones the guardrails block included.
 *
 * @param opts  Arguments of the run; not NULL.
 * @return The result; NULL with a pending error.
 * @exception dispatch_ToolContractError when a tool, or one of its
 *            arguments, would be offered that nothing here executes.
 */

CoreResult *loop_run(const struct loop_run_opts *opts);

#endif
