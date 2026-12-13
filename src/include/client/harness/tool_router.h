/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Generic provider-neutral tool execution and structured result lifecycle.
 *
 * The router holds every call to the same hard-policy gates, runs the
 * registered handler, and turns what it returned into an envelope that is
 * traced, sized for the model's context and stored. What a tool means stays
 * in its handler.
 */

#ifndef HARNESS_TOOL_ROUTER_H
#define HARNESS_TOOL_ROUTER_H

#include <common/sp.h>

#include <client/harness/tool_registry.h>

struct cancellation_token;
struct checkpoint;
struct checkpoint_manager;
struct hook_manager;
struct request_scope;
struct result_store;
struct trace_emitter;

/**
 * @brief How one tool call ended.
 */

enum tool_result_status {
	TOOL_RESULT_STATUS_OK,
	TOOL_RESULT_STATUS_FAILED,
	TOOL_RESULT_STATUS_CANCELLED,
	TOOL_RESULT_STATUS_DENIED,
	TOOL_RESULT_STATUS_INVALID_ARGUMENTS,
	TOOL_RESULT_STATUS_UNKNOWN_TOOL,
	TOOL_RESULT_STATUS_TIMEOUT,
	TOOL_RESULT_STATUS_CACHED,
};

/**
 * @brief The status's value: "ok", "failed", "cancelled", "denied",
 *        "invalid_arguments", "unknown_tool", "timeout" or "cached".
 *
 * @param status  Status to name.
 * @return A static string.
 */

const char *tool_result_status_str(enum tool_result_status status);

/**
 * @brief Reads a status from its value.
 *
 * @param value   Text to read; NULL matches nothing.
 * @param status  Receives the status when the text names one.
 * @return false when the text names none, and then *status is untouched.
 */

bool tool_result_status_parse(const char *value, enum tool_result_status *status);

/**
 * @brief What a handler returns: the output plus what it observed doing.
 *
 * Immutable once handed to the router.
 */

struct tool_handler_result {
	/**
	 * The whole structured result: stored, traced, and the identity the
	 * repeat ledger keeps. It may hold raw output that is not valid UTF-8;
	 * the router then replaces the invalid bytes in what it shows.
	 */

	const char *text;
	enum tool_result_status status; /**< TOOL_RESULT_STATUS_OK by default. */
	sp_val *exit_code;              /**< An int, or NULL when nothing exited. */
	const char *stdout;             /**< NULL by default. */
	const char *stderr;             /**< NULL by default. */
	sp_val *metadata;               /**< A dict; never NULL, empty by default. */
	bool mutation;                  /**< The call changed something. */
	struct sp_strv *affected_paths; /**< Never NULL; empty by default. */
	struct sp_strv *read_paths;     /**< Never NULL; empty by default. */
	const char *error_category;     /**< NULL by default. */
	const char *error_summary;      /**< NULL by default. */

	/**
	 * What the model is shown, when that differs from what is kept: a
	 * handler that can present its own result better than a blind size cap
	 * does so here. NULL means the two are the same.
	 */

	const char *model_text;
};

/**
 * @brief Builds a handler result with every other field at its default.
 *
 * Set the other fields directly.
 *
 * @param text  The whole output; NULL reads as "".
 * @return The result.
 */

struct tool_handler_result *tool_handler_result_new(const char *text);

/**
 * @brief A handler result once the router has traced, sized and stored it.
 *
 * text is the whole output; model_content is what fits in the model's
 * context, which for a large result is a preview naming result_reference.
 * Immutable once built: derive another one from a copy.
 */

struct tool_result_envelope {
	const char *tool_call_id;
	const char *action_id;
	const char *tool_name;
	bool success;                   /**< The status is ok or cached. */
	enum tool_result_status status;
	const char *text;
	const char *model_content;
	const char *category;           /**< A tool_category_str() value. */
	double duration_seconds;
	int64_t output_bytes;           /**< Size of the whole output, in bytes. */
	sp_val *exit_code;              /**< An int, or NULL when nothing exited. */
	const char *stdout;             /**< NULL by default. */
	const char *stderr;             /**< NULL by default. */
	sp_val *metadata;               /**< A dict; never NULL, empty by default. */
	bool truncated_for_model;
	bool mutation;
	struct sp_strv *affected_paths; /**< Never NULL; empty by default. */
	struct sp_strv *read_paths;     /**< Never NULL; empty by default. */
	const char *error_category;     /**< NULL by default. */
	const char *error_summary;      /**< NULL by default. */
	const char *result_reference;   /**< Where the whole result is stored, or NULL. */
};

/**
 * @brief Builds an envelope with every field at its zero value.
 *
 * Strings start NULL, numbers 0, flags false, the status ok; metadata and
 * the two path lists start empty. Set the fields directly.
 *
 * @return The envelope.
 */

struct tool_result_envelope *tool_result_envelope_new(void);

/**
 * @brief Runs one shell command across the caller's security boundary.
 *
 * A caller that only has the output text builds its answer with
 * tool_router_normalize_handler_result().
 *
 * @param ctx      The pointer set beside the callback.
 * @param command  The command line.
 * @return The result; NULL with a pending error, which the router turns into
 *         a failed result.
 */

typedef struct tool_handler_result *(*tool_router_command_executor_fn)(void *ctx,
								       const char *command);

/**
 * @brief Tells whether an earlier result is still in the conversation the
 *        next model request will carry.
 *
 * Only the caller knows what compaction and the context composer left in.
 * An error left pending is cleared by the router and read as "still there".
 *
 * @param ctx           The pointer set beside the callback.
 * @param tool_call_id  Identifier of the call that produced the result.
 * @return true while the model can still read that result.
 */

typedef bool (*tool_router_evidence_available_fn)(void *ctx, const char *tool_call_id);

/**
 * @brief Tells whether the turn has earned the right to write yet.
 *
 * Asked at the moment of the call, because the answer changes during the
 * turn as evidence arrives and a plan is accepted.
 *
 * @param ctx      The pointer set beside the callback.
 * @param target   The file the call is about, or "" for the general question.
 * @param reason   Receives the category of a refusal; left alone or set to
 *                 NULL or "" for "investigation_incomplete".
 * @param message  Receives what the model is told; left alone or set to NULL
 *                 or "" for "investigation incomplete".
 * @return true when the write may run. false with a pending error when the
 *         gate itself failed: the router propagates it.
 */

typedef bool (*tool_router_write_gate_fn)(void *ctx, const char *target, const char **reason,
					  const char **message);

/**
 * @brief Gives the outcomes where the tool never ran.
 *
 * "denied", "cancelled", "invalid_arguments" and "unknown_tool": nothing was
 * written, so nothing is stale.
 *
 * @return The shared set of tool_result_status_str() values: do not modify it.
 */

const struct sp_set *tool_router_not_executed(void);

/**
 * @brief Tells whether an outcome makes earlier reads stale.
 *
 * One answer, for the router's generation counter and for the caller's read
 * cache alike. The source of truth is the mutation, not the exit code: a
 * call that never executed changed nothing; an observed mutation, or a
 * "mutation_count" above zero, changed something whatever the exit code; a
 * "mutation_count" of zero was measured and changed nothing; without a
 * measurement "potentially_mutating" decides.
 *
 * @param status    How the call ended.
 * @param mutation  Whether the handler observed a mutation.
 * @param metadata  The result's metadata dict; NULL reads as empty.
 * @return true when earlier reads may be stale.
 */

bool tool_router_invalidates_reads(enum tool_result_status status, bool mutation,
				   const sp_val *metadata);

/** @brief How many times the same call may fail before the router stops running it. */

#define TOOL_ROUTER_MAX_FAILED_REPEATS 2

/** @brief How many times the same call may be answered again before it is refused. */

#define TOOL_ROUTER_MAX_CACHED_REPEATS 1

/**
 * @brief Cache key of the per-task repeat ledger.
 *
 * Every plain key of the execution cache is a command string, cleared after
 * a mutation; a reserved key starts with the byte 0x01, which no command
 * starts with, and stays. The value is a dict with "failed" and "cached"
 * (signature to count), "evidence" (signature to {"tool_call_id", "content",
 * "result_reference"}) and "generation" (the number of mutations seen).
 */

#define TOOL_ROUTER_REPEAT_KEY "\001tool_router.REPEAT_KEY"

/**
 * @brief Gives the fingerprint of one call: its tool, its arguments, its generation.
 *
 * The arguments are rendered as JSON with sorted keys, so the same arguments
 * in another order are the same action. The generation is what makes a real
 * write, and only a real write, forget an observation. The "default" toolset
 * leaves the name bare; any other prefixes it.
 *
 * @param name        Tool name.
 * @param arguments   The call's arguments; any value.
 * @param generation  Mutations seen so far; 0 for an identity that ignores them.
 * @param toolset     Registry namespace; NULL reads as "default".
 * @return "<generation>:<name>:<arguments>".
 */

char *tool_router_action_signature(const char *name, const sp_val *arguments, int64_t generation,
				   const char *toolset);

/**
 * @brief Everything one call is judged and run with.
 *
 * Mutable: the caller fills it and may change it between calls. A handler
 * receives a copy whose action_id is set.
 */

struct tool_execution_context {
	const char *task_id;
	struct trace_emitter *trace;

	/**
	 * The turn's cache, a dict shared by every call of the turn. See
	 * TOOL_ROUTER_REPEAT_KEY for its reserved keys.
	 */

	sp_val *cache;
	struct result_store *result_store; /**< NULL: large results are not stored. */

	/** Boundary a command without a handler crosses; NULL denies it. */

	tool_router_command_executor_fn command_executor;
	void *command_executor_ctx;
	sp_val *metadata; /**< A dict; never NULL, empty by default. */

	/** Never NULL: the token that is never cancelled by default. */

	struct cancellation_token *cancellation;
	struct checkpoint_manager *checkpoint_manager; /**< NULL by default. */
	struct checkpoint *checkpoint;                 /**< NULL by default. */
	const char *action_id;                         /**< NULL outside a handler. */
	const char *role;                              /**< "main" by default. */

	/** NULL means "assume the result is still in the conversation". */

	tool_router_evidence_available_fn evidence_available;
	void *evidence_available_ctx;

	/**
	 * The request forbade changing anything: every mutating tool is
	 * refused, and the command boundary drops workspace write.
	 */

	bool read_only;

	/**
	 * Read-only because the request is a question about a change. The
	 * refusal then says so, instead of citing a prohibition nobody wrote.
	 */

	bool advisory;

	/**
	 * What the turn asked about, in the tree it runs in. Bounds where
	 * writes may land and where commands may look. NULL: unbounded.
	 */

	struct request_scope *scope;

	/** NULL means no gate, which is every turn the lifecycle does not govern. */

	tool_router_write_gate_fn write_gate;
	void *write_gate_ctx;

	/**
	 * The session's permission mode by its value ("safe", "ask", "auto").
	 * "" means not stated, and then no tool is refused for its mode.
	 */

	const char *execution_mode;
};

/**
 * @brief Builds an execution context with its required fields.
 *
 * The other fields start at the defaults struct tool_execution_context
 * documents. Set them directly.
 *
 * @param task_id  Task the calls belong to.
 * @param trace    Where the calls are traced.
 * @param cache    The turn's cache, a dict kept by reference.
 * @return The context.
 */

struct tool_execution_context *tool_execution_context_new(const char *task_id,
							  struct trace_emitter *trace,
							  sp_val *cache);

/**
 * @brief Routes registered calls; concrete semantics remain in handlers.
 */

struct tool_router {
	struct tool_registry *registry;
	struct hook_manager *hooks;
};

/**
 * @brief Builds a router over a registry.
 *
 * @param registry  Registry the calls are looked up in.
 * @param hooks     Hooks told about every call; NULL for a manager with none.
 * @return The router.
 */

struct tool_router *tool_router_new(struct tool_registry *registry, struct hook_manager *hooks);

/**
 * @brief Gives the hard-policy verdict alone.
 *
 * Exactly the gates tool_router_execute() applies before it runs anything
 * (cancellation, unknown tool, role, read-only and advisory turns, target
 * and sibling write scope, project and shell scope, the write gate, the
 * session's mode, argument validation) and none of what follows them: no
 * repetition ledger, no result cache, no execution. It is what an execution
 * core that runs its own tools asks first. A refusal is traced as a failed
 * call and reported to the failure hook.
 *
 * @param self       Router.
 * @param context    Execution context of the call.
 * @param name       Tool name.
 * @param arguments  The call's arguments; anything but a dict is refused.
 * @param toolset    Registry namespace; NULL reads as "default".
 * @return NULL to allow the call, or the refusal text. NULL is also returned
 *         with a pending error when the trace, a hook, the write gate or a
 *         scope check failed: test sp_err().
 */

const char *tool_router_authorize(struct tool_router *self, struct tool_execution_context *context,
				  const char *name, const sp_val *arguments, const char *toolset);

/**
 * @brief Authorises one call, runs it and reports what it did.
 *
 * After the policy gates, the identical call that already failed
 * TOOL_ROUTER_MAX_FAILED_REPEATS times, or whose answer is still visible in
 * the context, is refused without running. Otherwise the registered handler
 * runs (or, for a command without one, the context's command executor), and
 * whatever it returns or raises becomes an envelope: traced, reported to the
 * hooks, cut to the tool's result policy and stored when too large. A
 * mutation moves the ledger's generation on, which makes earlier reads new
 * actions again.
 *
 * @param self          Router.
 * @param context       Execution context of the call.
 * @param tool_call_id  Identifier of the call in the model's message.
 * @param name          Tool name.
 * @param arguments     The call's arguments; anything but a dict is refused.
 * @param toolset       Registry namespace; NULL reads as "default".
 * @return The envelope, whatever the outcome of the tool. NULL with a pending
 *         error only when the routing itself failed (the trace, a hook, the
 *         write gate, a scope check, the result store) or was interrupted.
 */

struct tool_result_envelope *tool_router_execute(struct tool_router *self,
						 struct tool_execution_context *context,
						 const char *tool_call_id, const char *name,
						 const sp_val *arguments, const char *toolset);

/**
 * @brief Reads a result out of the text protocol older handlers speak.
 *
 * The outcome is encoded in the text: a leading "CANCELLED" is a
 * cancellation, a leading "ERROR" a failure (a timeout when it says "timed
 * out"), a non-zero "(exit N)" a failure, a leading "(ALREADY EXECUTED" a
 * cached answer, anything else a success. A result that is neither ok nor
 * cached takes its status value as error category and the first 240 code
 * points of its first line as error summary.
 *
 * @param text  What the handler produced; NULL reads as "".
 * @return The structured result.
 */

struct tool_handler_result *tool_router_normalize_handler_result(const char *text);

#endif
