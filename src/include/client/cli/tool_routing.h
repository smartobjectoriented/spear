/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The tool registry, its routing, and the coding core's host ports.
 *
 * The agent core decides what to call and how results read; every path,
 * write, deletion and command it asks for crosses the same checks here as any
 * other tool call of the session.
 */

#ifndef CLI_TOOL_ROUTING_H
#define CLI_TOOL_ROUTING_H

#include <common/sp.h>

struct agent_context;
struct cancellation_token;
struct spear_host;
struct tool_record;
struct tool_registry;
struct tool_result_envelope;
struct tool_router;
struct trace_emitter;

/**
 * @brief Receives the audit record of one completed call of the coding core.
 *
 * @param ctx   The caller's own state.
 * @param item  The record, with the observed effect already in its metadata.
 */

typedef void (*tool_routing_record_fn)(void *ctx, struct tool_record *item);

/**
 * @brief Projects a router result into the core's canonical audit record.
 *
 * The record's result is the content the model was shown, not the full stored
 * text. A mutation whose effect was partial, unverified or failed, or whose
 * recovery failed, is not ok; a no-op names no changed path.
 *
 * @param envelope   The router's result.
 * @param arguments  The call's arguments, a dict.
 * @return The record.
 */

struct tool_record *tool_routing_envelope_to_record(const struct tool_result_envelope *envelope,
						    const sp_val *arguments);

/**
 * @brief Builds the control plane for one coding turn.
 *
 * The host's ports authorise each call through the router, resolve paths
 * under the workspace policy, write and delete through the verified mutation
 * boundary, run commands under the turn's restriction, and hand each
 * completed call to @p record with what was observed.
 *
 * @param agent_context  The turn's agent context.
 * @param cache          The turn's cache, a dict; the turn's observation
 *                       ledger is stored in it under "observation_ledger".
 * @param record         Called with every completed call's record; a pending error it
 *                       leaves is propagated.
 * @param record_ctx     Passed to @p record.
 * @return The host; NULL with a pending error.
 */

struct spear_host *tool_routing_coding_host(struct agent_context *agent_context, sp_val *cache,
					    tool_routing_record_fn record, void *record_ctx);

/**
 * @brief Assembles the session's registry: every declared tool with its handler.
 *
 * The native declarations get the handlers of tool_handlers.h, the coding
 * tools a handler that refuses outside the agent core, and three tools hidden
 * from the model are added: save_skill, search_history and web_search. The
 * standard tool service registers its own.
 *
 * @return A new registry; NULL with a pending error.
 */

struct tool_registry *tool_routing_build_tool_registry(void);

/**
 * @brief Gives the session's registry, assembled on first use.
 *
 * @return The registry; NULL with a pending error when it could not be built.
 */

struct tool_registry *tool_routing_tool_registry(void);

/**
 * @brief Gives the session's router, which routes over tool_routing_tool_registry().
 *
 * @return The router; NULL with a pending error when it could not be built.
 */

struct tool_router *tool_routing_tool_router(void);

/**
 * @brief Gives the tools a turn with no bound standard offers, in canonical form.
 *
 * Model-visible tools other than the standard's own and the coding core's;
 * the web tools are left out of an offline session.
 *
 * @return A vector of struct tool_definition *; NULL with a pending error.
 */

struct sp_vec *tool_routing_canonical_tools(void);

/**
 * @brief Gives the same tools as tool_routing_canonical_tools() as chat-completion functions.
 *
 * @return A list of {"type": "function", "function": {...}} dicts; NULL with
 *         a pending error.
 */

sp_val *tool_routing_tools(void);

/**
 * @brief Optional arguments of tool_routing_route_tool_envelope().
 */

struct tool_routing_route_opts {
	const char *task_id;				/**< NULL: a new task id. */
	struct trace_emitter *trace;			/**< NULL: the session's trace. */
	const char *tool_call_id;			/**< NULL: a new action id. */
	struct cancellation_token *cancellation;	/**< NULL: never cancelled. */
	struct agent_context *agent_context;		/**< NULL: outside any turn. */
};

/**
 * @brief Routes one tool call through the router and files what the router refused.
 *
 * Hands the turn's lifecycle to the handlers through the cache, runs the call,
 * audits a mutation the router denied before its handler ran and announces it
 * on screen, and journals the standard's search and fetch events in the
 * session.
 *
 * @param name   Tool name.
 * @param args   The call's arguments, a dict.
 * @param cache  The turn's cache, a dict.
 * @param opts   NULL for the defaults.
 * @return The router's result; NULL with a pending error.
 */

struct tool_result_envelope *
tool_routing_route_tool_envelope(const char *name, const sp_val *args, sp_val *cache,
				 const struct tool_routing_route_opts *opts);

/**
 * @brief Routes one tool call and returns its full text.
 *
 * A facade for callers that apply a tool outside the model loop. Inside a turn
 * the result is recorded in the agent runtime as any other.
 *
 * @param name           Tool name.
 * @param args           The call's arguments, a dict.
 * @param cache          The turn's cache, a dict.
 * @param agent_context  The turn's agent context, or NULL outside any turn.
 * @return The whole result text; NULL with a pending error.
 */

char *tool_routing_execute_tool(const char *name, const sp_val *args, sp_val *cache,
				struct agent_context *agent_context);

#endif
