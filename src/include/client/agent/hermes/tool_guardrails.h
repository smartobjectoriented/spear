/* SPDX-License-Identifier: MIT */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * agent/tool_guardrails.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Tool-call loop guardrails.
 *
 * The controller has no side effect: it tracks the tool calls of one turn
 * and returns decisions. The runtime decides whether a decision becomes
 * warning guidance, a synthetic tool result or a controlled halt of the turn.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its agent/tool_guardrails module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged; safe_json_loads, a helper of its utils module, lives here too.
 * Copyright (c) 2025 Nous Research. MIT License -- see THIRD_PARTY_NOTICES.md
 * at the repository root.
 */

#ifndef AGENT_HERMES_TOOL_GUARDRAILS_H
#define AGENT_HERMES_TOOL_GUARDRAILS_H

#include <common/sp.h>

/**
 * @brief Consecutive identical calls after which the loop notice is added.
 *
 * Same tool, same canonical arguments, same result. Three tolerates one
 * legitimate double check.
 */

#define TOOL_GUARDRAILS_STALL_GUARD_IDENTICAL_CALL_THRESHOLD 3

/**
 * @brief Smallest result, in characters, a reference stub may replace.
 *
 * Below it the stub saves nothing worth the lost locality.
 */

#define TOOL_GUARDRAILS_IDENTICAL_RESULT_STUB_MIN_CHARS 512

/**
 * @brief Caps on the calls of runaway-prone tools within one turn.
 *
 * A ceiling on the total count of a tool in the turn, whatever the calls
 * are and whether hard stops are enabled or not. 0 disables a cap.
 */

struct loop_cap_config {
	int64_t max_web_searches; /**< web_search calls; 50 by default. */
	int64_t max_subagents;    /**< Subagents spawned by delegate_task; 50 by default. */
};

/**
 * @brief Thresholds of the per-turn tool-call loop detection.
 *
 * Warnings never prevent a tool from running. Hard stops are opt-in for the
 * interactive platforms and on by default for the unattended ones, where
 * nobody can interrupt a model that ignores the warnings.
 */

struct tool_call_guardrail_config {
	bool warnings_enabled;                  /**< true by default. */
	bool hard_stop_enabled;                 /**< false by default. */
	bool non_interactive_hard_stop_enabled; /**< true by default. */
	int64_t exact_failure_warn_after;       /**< 2 by default. */
	int64_t exact_failure_block_after;      /**< 5 by default. */
	int64_t same_tool_failure_warn_after;   /**< 3 by default. */
	int64_t same_tool_failure_halt_after;   /**< 8 by default. */
	int64_t no_progress_warn_after;         /**< 2 by default. */
	int64_t no_progress_block_after;        /**< 5 by default. */
	const struct sp_set *idempotent_tools;  /**< tool_guardrails_idempotent_tool_names(). */
	const struct sp_set *mutating_tools;    /**< tool_guardrails_mutating_tool_names(). */
	struct loop_cap_config *loop_caps;      /**< Never NULL. */
};

/**
 * @brief What observing one completed call gives the stall guards.
 *
 * Both may be set for the same call: the stub replaces the result and the
 * notice is appended after it.
 */

struct identical_call_observation {
	const char *notice; /**< Loop notice to append after the result; NULL for none. */
	const char *stub;   /**< Reference that replaces a duplicate result; NULL for none. */
};

/** @brief Stable, non-reversible identity of a tool name and its canonical arguments. */

struct tool_call_signature {
	const char *tool_name;
	const char *args_hash; /**< SHA-256 of the canonical arguments, in hexadecimal. */
};

/** @brief Decision of the guardrail controller about one tool call. */

struct tool_guardrail_decision {
	const char *action;    /**< "allow", "warn", "block" or "halt"; "allow" by default. */
	const char *code;      /**< Reason, e.g. "same_tool_failure_halt"; "allow" by default. */
	const char *message;   /**< Guidance for the model; "" by default. */
	const char *tool_name; /**< "" by default. */
	int64_t count;         /**< Occurrences that led to the decision. */
	struct tool_call_signature *signature; /**< NULL when none. */
};

/**
 * @brief Controller of the repeated failed or non-progressing calls of a turn.
 *
 * Only config is meant to be read from outside; the rest is the state that
 * tool_call_guardrail_controller_reset_for_turn() clears. The dicts keyed by
 * signature use a string made of the tool name and the arguments hash.
 */

struct tool_call_guardrail_controller {
	struct tool_call_guardrail_config *config;
	sp_val *exact_failure_counts;     /**< Signature to its count of failures. */
	sp_val *same_tool_failure_counts; /**< Tool name to its count of failures. */
	sp_val *progress_since_failure;   /**< Signature to "a mutation landed since". */
	sp_val *no_progress;              /**< Signature to [result hash, repeat count]. */
	struct tool_guardrail_decision *halt_decision; /**< Blocking decision of the turn. */
	struct tool_call_signature *identical_streak_sig; /**< Call of the current streak. */
	const char *identical_streak_result_hash;
	int64_t identical_streak_count;
	const char *identical_streak_first_call_id; /**< Call that carries the full result. */
	sp_val *persisted_result_paths;   /**< Call id to the file its result went to. */
	int64_t turn_web_search_count;
	int64_t turn_subagent_count;
};

/**
 * @brief Parses JSON without failing.
 *
 * @param text  JSON text; may be NULL.
 * @param dflt  Value returned when the text does not parse.
 * @return The parsed value (a JSON null gives None), or dflt.
 */

sp_val *tool_guardrails_safe_json_loads(const char *text, sp_val *dflt);

/**
 * @brief The read-only tools whose repeated identical result is no progress.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_idempotent_tool_names(void);

/**
 * @brief The tools that change state; never treated as idempotent.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_mutating_tool_names(void);

/**
 * @brief The tools that are legitimately called again with the same arguments.
 *
 * Background-process management: an unchanged answer is a normal poll.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_stall_guard_repeatable_tools(void);

/**
 * @brief The tools whose failure is an ordinary outcome of legitimate work.
 *
 * A red test run, a failing build during a fix loop, a page that times out.
 * The count of failures of different commands never halts them.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_failure_tolerant_tool_names(void);

/**
 * @brief The tools whose success makes the next identical retry a new attempt.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_progress_reset_tool_names(void);

/**
 * @brief Whether a tool is exempt from the identical-call loop notice.
 *
 * The tools of tool_guardrails_stall_guard_repeatable_tools() and the pollers
 * named by convention, whose name ends with "_get_result" or "_poll".
 *
 * @param tool_name  Name of the tool.
 * @return true for a tool that may be repeated unchanged.
 */

bool tool_guardrails_is_stall_guard_repeatable(const char *tool_name);

/**
 * @brief Creates the caps with their defaults.
 *
 * @return The caps.
 */

struct loop_cap_config *loop_cap_config_new(void);

/**
 * @brief Builds the caps from the "loop_caps" section of the configuration.
 *
 * A key that is absent, negative or not a number keeps its default; 0 is
 * valid and disables the cap.
 *
 * @param data  The section; anything but a dict gives the defaults.
 * @return The caps.
 */

struct loop_cap_config *loop_cap_config_from_mapping(const sp_val *data);

/**
 * @brief Creates the thresholds with their defaults.
 *
 * @return The configuration.
 */

struct tool_call_guardrail_config *tool_call_guardrail_config_new(void);

/**
 * @brief Builds the thresholds from the "tool_loop_guardrails" configuration section.
 *
 * Thresholds are read from the "warn_after" and "hard_stop_after" sub-dicts
 * (keys "exact_failure", "same_tool_failure", "idempotent_no_progress"), then
 * from the flat keys named as the fields; a value below 1 keeps the default.
 * On a platform that is neither interactive ("cli", "tui", "desktop", "acp")
 * nor a supervised task loop ("subagent", "api_server"), hard stops are
 * forced on unless non_interactive_hard_stop_enabled is false.
 *
 * @param data      The section; anything but a dict gives the defaults.
 * @param platform  Name of the platform the session runs on; may be NULL.
 * @return The configuration.
 */

struct tool_call_guardrail_config *tool_call_guardrail_config_from_mapping(const sp_val *data,
									    const char *platform);

/**
 * @brief Creates an observation with neither notice nor stub.
 *
 * @return The observation.
 */

struct identical_call_observation *identical_call_observation_new(void);

/**
 * @brief Creates a signature from its two fields.
 *
 * @param tool_name  Name of the tool.
 * @param args_hash  Hash of its canonical arguments.
 * @return The signature.
 */

struct tool_call_signature *tool_call_signature_new(const char *tool_name,
						    const char *args_hash);

/**
 * @brief Computes the signature of a call.
 *
 * @param tool_name  Name of the tool.
 * @param args       Parsed arguments; None reads as an empty dict.
 * @return The signature; NULL with a pending error on failure.
 * @exception TypeError when args is neither None, an empty value nor a dict.
 */

struct tool_call_signature *tool_call_signature_from_call(const char *tool_name,
							  const sp_val *args);

/**
 * @brief The signature as public metadata, without the argument values.
 *
 * @param self  The signature.
 * @return A dict with "tool_name" and "args_hash".
 */

sp_val *tool_call_signature_to_metadata(const struct tool_call_signature *self);

/**
 * @brief Whether two signatures name the same call.
 *
 * @param a  A signature, or NULL.
 * @param b  A signature, or NULL.
 * @return true when both fields are equal, or both signatures are NULL.
 */

bool tool_call_signature_eq(const struct tool_call_signature *a,
			    const struct tool_call_signature *b);

/**
 * @brief Creates a decision that allows the call, with the default fields.
 *
 * @return The decision.
 */

struct tool_guardrail_decision *tool_guardrail_decision_new(void);

/**
 * @brief Whether the tool may run: the action is "allow" or "warn".
 *
 * @param self  The decision.
 * @return true when the call is not refused.
 */

bool tool_guardrail_decision_allows_execution(const struct tool_guardrail_decision *self);

/**
 * @brief Whether the turn must stop: the action is "block" or "halt".
 *
 * @param self  The decision.
 * @return true for a hard stop.
 */

bool tool_guardrail_decision_should_halt(const struct tool_guardrail_decision *self);

/**
 * @brief The decision as metadata.
 *
 * @param self  The decision.
 * @return A dict with "action", "code", "message", "tool_name", "count" and,
 *         when there is a signature, "signature".
 */

sp_val *tool_guardrail_decision_to_metadata(const struct tool_guardrail_decision *self);

/**
 * @brief The canonical JSON of parsed tool arguments: sorted keys, compact.
 *
 * @param args  Parsed arguments.
 * @return The JSON text; NULL with a pending error on failure.
 * @exception TypeError when args is not a dict.
 */

char *tool_guardrails_canonical_tool_args(const sp_val *args);

/**
 * @brief Classifies a tool result as a failure, as the user-visible error tag does.
 *
 * A fallback for the callers that were not told whether the call failed. A
 * file mutation that landed is a success. For "terminal" only a non-zero
 * "exit_code" fails; "memory" fails when full; otherwise a result that
 * starts with "Error", or whose first 500 characters hold an "error" or
 * "failed" JSON key, fails.
 *
 * @param tool_name  Name of the tool that ran.
 * @param result     Its result text; NULL gives a success.
 * @param suffix     Receives the tag (" [exit 2]", " [full]", " [error]") or
 *                   "" for a success; may be NULL.
 * @return true when the result is a failure.
 */

bool tool_guardrails_classify_tool_failure(const char *tool_name, const char *result,
					    const char **suffix);

/**
 * @brief Creates a controller, ready for a turn.
 *
 * @param config  Thresholds; NULL takes the defaults.
 * @return The controller.
 */

struct tool_call_guardrail_controller *
tool_call_guardrail_controller_new(struct tool_call_guardrail_config *config);

/**
 * @brief Forgets everything observed: counts, streak, halt decision and caps.
 *
 * Called at the start of every turn, which is what makes the limits apply
 * within one turn rather than over the session.
 *
 * @param self  The controller.
 */

void tool_call_guardrail_controller_reset_for_turn(struct tool_call_guardrail_controller *self);

/**
 * @brief The blocking decision reached in this turn.
 *
 * @param self  The controller.
 * @return The last block or halt decision; NULL when there is none.
 */

struct tool_guardrail_decision *
tool_call_guardrail_controller_halt_decision(const struct tool_call_guardrail_controller *self);

/**
 * @brief Decides whether a call may run.
 *
 * The per-turn caps on web_search and on the subagents spawned by
 * delegate_task come first and count the call when they let it through.
 * With hard stops enabled, a call is then blocked when it already failed
 * exact_failure_block_after times with these arguments and nothing landed
 * since, or when an idempotent call already returned the same result
 * no_progress_block_after times.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool about to run.
 * @param args       Its parsed arguments; anything but a dict reads as {}.
 * @return An "allow" or a "block" decision, never NULL.
 */

struct tool_guardrail_decision *
tool_call_guardrail_controller_before_call(struct tool_call_guardrail_controller *self,
					   const char *tool_name, const sp_val *args);

/**
 * @brief Records the outcome of a call and decides what to tell the model.
 *
 * A failure counts for its exact arguments and for its tool; a mutation that
 * landed in between restarts the exact count, the retry being a new attempt.
 * A success clears the counts of the call, and an idempotent call that
 * returns the same result again counts as no progress. Gives a "halt" when
 * hard stops are enabled and a tool that is not failure tolerant failed
 * same_tool_failure_halt_after times, a "warn" from the warning thresholds
 * on, "allow" otherwise.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool that ran.
 * @param args       Its parsed arguments; anything but a dict reads as {}.
 * @param result     Its result text; may be NULL.
 * @param failed     Whether the call failed, as a bool value; None lets
 *                   tool_guardrails_classify_tool_failure() decide.
 * @return The decision, never NULL.
 */

struct tool_guardrail_decision *
tool_call_guardrail_controller_after_call(struct tool_call_guardrail_controller *self,
					  const char *tool_name, const sp_val *args,
					  const char *result, const sp_val *failed);

/**
 * @brief Tracks the consecutive identical calls, for the loop notice only.
 *
 * tool_call_guardrail_controller_observe_call() without a call identifier
 * and for a call that did not fail.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool that ran.
 * @param args       Its parsed arguments; anything but a dict reads as {}.
 * @param result     Its result text; NULL never forms a streak.
 * @return The notice; NULL when there is none.
 */

const char *
tool_call_guardrail_controller_observe_identical_call(struct tool_call_guardrail_controller *self,
						      const char *tool_name, const sp_val *args,
						      const char *result);

/**
 * @brief Tracks the consecutive identical calls: loop notice and duplicate stub.
 *
 * The streak is the run of calls with the same tool, the same canonical
 * arguments and the same result; any other call or a changed result restarts
 * it. From TOOL_GUARDRAILS_STALL_GUARD_IDENTICAL_CALL_THRESHOLD on, a tool
 * that is not repeatable gets the notice, and with hard stops enabled a
 * streak of no_progress_block_after sets the halt decision. From the second
 * call on, a result of TOOL_GUARDRAILS_IDENTICAL_RESULT_STUB_MIN_CHARS or
 * more that did not fail gets a stub that refers to the first one; pollers
 * are stubbed too. The call itself always ran: only what enters the context
 * is deduplicated.
 *
 * @param self          The controller.
 * @param tool_name     Name of the tool that ran.
 * @param args          Its parsed arguments; anything but a dict reads as {}.
 * @param result        Its result text; NULL (a result that is not a plain
 *                      string) never forms a streak.
 * @param tool_call_id  Identifier of the call; "" or NULL when unknown.
 * @param failed        Whether the call failed: a failure is never stubbed.
 * @return The observation, never NULL.
 */

struct identical_call_observation *
tool_call_guardrail_controller_observe_call(struct tool_call_guardrail_controller *self,
					    const char *tool_name, const sp_val *args,
					    const char *result, const char *tool_call_id,
					    bool failed);

/**
 * @brief Remembers the file a result was persisted to, out of the context.
 *
 * A later stub that refers to this result then carries the path, so that the
 * reference cannot dangle. Ignored when either argument is empty.
 *
 * @param self          The controller.
 * @param tool_call_id  Identifier of the call whose result was persisted.
 * @param file_path     Path of the file.
 */

void tool_call_guardrail_controller_record_persisted_result(
	struct tool_call_guardrail_controller *self, const char *tool_call_id,
	const char *file_path);

/**
 * @brief The tool message content that stands for a blocked call.
 *
 * @param decision  The blocking decision.
 * @return JSON text with "error" (the message) and "guardrail" (the metadata).
 */

char *tool_guardrails_toolguard_synthetic_result(const struct tool_guardrail_decision *decision);

/**
 * @brief Appends the guidance of a decision to a tool result.
 *
 * Only for a "warn" or a "halt" that carries a message.
 *
 * @param result    Content of the tool result; NULL reads as "".
 * @param decision  The decision.
 * @return The result followed by the bracketed guidance, or result itself.
 */

const char *
tool_guardrails_append_toolguard_guidance(const char *result,
					  const struct tool_guardrail_decision *decision);

#endif
