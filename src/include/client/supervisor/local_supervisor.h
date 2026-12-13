/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * A local supervisor over a SPEAR session the bridge drives.
 *
 *     spear-supervisor plan.json [--state-dir DIR] [--url URL]
 *                      [--interval S] [--step] [--run] [--status]
 *                      [--journal] [--review accept|refuse] [--stop]
 *
 * The supervisor is an operator-controlled process. It reads an explicit,
 * finite, operator-authored plan (a worker session and an ordered list of
 * items, each one message and its acceptance predicate) and drives it one
 * item at a time through the authenticated loopback bridge:
 *
 *     ready -> intent -> submitted -> running -> review -> next | blocked | done
 *
 * An item is never dispatched twice: the durable intent is written before
 * the send, and a restart that finds an intent it cannot reconcile stops
 * blocked for the operator. Idle alone is never a validated turn: an item
 * passes only when its predicate ("contains", "not_contains",
 * "tool_calls_at_least", "tool_status_ok", "manual"), a configured reviewer
 * or the operator passes it. Nothing in the worker's output is authority.
 *
 * Evidence is attributed to exactly the dispatched turn. A durable baseline
 * (console cursor, messages_sent counter, session identity, known audit ids)
 * is recorded before the send; after the turn the counter must have advanced
 * by exactly one, the console is read from the baseline cursor, and the
 * audit is found by change against the baseline, never by "newest". Anything
 * missing, ambiguous, incomplete, malformed or unverifiable blocks the item.
 *
 * State lives under $SPEAR_STATE_DIR/supervisor, atomic, under the
 * per-directory controller lock and the per-worker lease.
 */

#ifndef SUPERVISOR_LOCAL_SUPERVISOR_H
#define SUPERVISOR_LOCAL_SUPERVISOR_H

#include <common/sp.h>
#include <client/supervisor/local_supervisor_review.h>

struct client;
struct journal;

/**
 * @brief Protocol version announced to the bridge.
 */

#define LOCAL_SUPERVISOR_PROTOCOL "2026-07-28"

/**
 * @brief Version of the supervisor's state document.
 */

#define LOCAL_SUPERVISOR_SCHEMA_VERSION 1

/**
 * @brief Bounds of what the supervisor may do with the worker session.
 */

#define LOCAL_SUPERVISOR_MAX_MESSAGE_CHARS 65536
#define LOCAL_SUPERVISOR_MAX_POLL_SECONDS 110
#define LOCAL_SUPERVISOR_MAX_PLAN_ITEMS 256

/**
 * @brief Page budget of one evidence read; a read running past it is incomplete.
 */

#define LOCAL_SUPERVISOR_MAX_EVIDENCE_READS 64

/**
 * @brief The states an item moves through.
 *
 * "intent" is the durable promise to send; "submitted" means the send was
 * acknowledged; "running" the turn is open; "review" the turn ended and the
 * predicate, the reviewer or the operator must judge.
 */

#define LOCAL_SUPERVISOR_ITEM_READY "ready"
#define LOCAL_SUPERVISOR_ITEM_INTENT "intent"
#define LOCAL_SUPERVISOR_ITEM_SUBMITTED "submitted"
#define LOCAL_SUPERVISOR_ITEM_RUNNING "running"
#define LOCAL_SUPERVISOR_ITEM_REVIEW "review"
#define LOCAL_SUPERVISOR_ITEM_PASSED "passed"
#define LOCAL_SUPERVISOR_ITEM_FAILED "failed"
#define LOCAL_SUPERVISOR_ITEM_BLOCKED "blocked"

/**
 * @brief The states the whole controller sits in, distinct from an item's.
 */

#define LOCAL_SUPERVISOR_CTRL_IDLE "idle"
#define LOCAL_SUPERVISOR_CTRL_RUNNING "running"
#define LOCAL_SUPERVISOR_CTRL_WAITING "waiting"
#define LOCAL_SUPERVISOR_CTRL_BLOCKED "blocked"
#define LOCAL_SUPERVISOR_CTRL_DONE "done"
#define LOCAL_SUPERVISOR_CTRL_STOPPED "stopped"

/**
 * @brief The controller states that end a run.
 *
 * @return "done", "blocked", "stopped", "waiting", in that order.
 */

const struct sp_strv *local_supervisor_run_ends(void);

/**
 * @brief Why the controller stopped.
 */

#define LOCAL_SUPERVISOR_STOP_OPERATOR "operator_stop"
#define LOCAL_SUPERVISOR_STOP_UNRECONCILABLE "unreconcilable_send"

/**
 * @brief Why an item parks instead of passing.
 *
 * Each one is a failure to attribute or verify the turn's evidence, never an
 * absence of work.
 */

#define LOCAL_SUPERVISOR_REASON_EVIDENCE_UNATTRIBUTABLE "evidence_unattributable"
#define LOCAL_SUPERVISOR_REASON_EVIDENCE_UNREADABLE "evidence_unreadable"
#define LOCAL_SUPERVISOR_REASON_TURN_UNVERIFIED "turn_unverified"
#define LOCAL_SUPERVISOR_REASON_EVIDENCE_INCOMPLETE "evidence_incomplete"
#define LOCAL_SUPERVISOR_REASON_WORKER_EXITED "worker_exited"
#define LOCAL_SUPERVISOR_REASON_ITEM_FAILED "item_failed"
#define LOCAL_SUPERVISOR_REASON_TURN_OUTCOME_UNKNOWN "turn_outcome_unknown"

/**
 * @brief The only outcome the bridge may have observed for a turn that passes.
 */

#define LOCAL_SUPERVISOR_OUTCOME_CALM "idle"

/**
 * @brief The only terminal reason that may pass an item.
 *
 * An absent reason means the bridge cannot say how its turn ended; any other
 * value is a turn that did not complete.
 */

#define LOCAL_SUPERVISOR_REASON_COMPLETED "completed"

/**
 * @brief The terminal reasons of a known, attributable abnormal ending.
 *
 * Every reason the runtime can name except "completed" and "interrupted":
 * an interrupted turn is the ambiguous ending and is never collectable.
 *
 * @return The set of reason values.
 */

const struct sp_set *local_supervisor_abnormal_reasons(void);

/**
 * @brief The abnormal endings worth one scoped corrective attempt.
 *
 * A stall or a budget run out. A refusal, a model failure, a malformed turn
 * or a runtime failure is the operator's to decide.
 *
 * @return The set of reason values, a subset of local_supervisor_abnormal_reasons().
 */

const struct sp_set *local_supervisor_recoverable_reasons(void);

/**
 * @brief Most dispatches one item may take: the first plus two scoped repairs.
 */

#define LOCAL_SUPERVISOR_MAX_ITEM_ATTEMPTS 3

/**
 * @brief The marker a command's nonzero exit code is recorded under.
 *
 * The runtime cuts a recorded result before keeping it, so a result cut
 * under the marker is incomplete evidence, never a pass.
 */

#define LOCAL_SUPERVISOR_RESULT_MARK "\n(exit "
#define LOCAL_SUPERVISOR_RESULT_MARK_DIGITS 8

/**
 * @brief The marker a corrective instruction is appended under, and its bound.
 */

#define LOCAL_SUPERVISOR_REPAIR_MARK "[corrective instruction]"
#define LOCAL_SUPERVISOR_MAX_REPAIR_CHARS 2000

/**
 * @brief Why a bounded recovery stops instead of retrying.
 */

#define LOCAL_SUPERVISOR_STOP_REPAIR_DECLINED "repair_declined"
#define LOCAL_SUPERVISOR_STOP_REPAIR_EXHAUSTED "repair_exhausted"
#define LOCAL_SUPERVISOR_STOP_REPAIR_UNAVAILABLE "repair_unavailable"
#define LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE "repair_unusable"

/**
 * @brief The tools that run a command and so record a terminal exit code.
 *
 * @return The set "bash", "terminal".
 */

const struct sp_set *local_supervisor_command_tools(void);

/**
 * @brief Where the per-worker leases live: $SPEAR_STATE_DIR/supervisor-leases.
 *
 * One location for the machine, not the controller's own state directory.
 * The environment is read once, at the first call.
 *
 * @return The directory, under /state when SPEAR_STATE_DIR is unset.
 */

const char *local_supervisor_lease_root(void);

/**
 * @brief The operator's plan is not one this supervisor may run.
 */

SP_EXC_DECLARE(PlanError);

/**
 * @brief A failure that stops the run for the operator.
 */

SP_EXC_DECLARE(SupervisorError);

/**
 * @brief The evidence of a finished turn cannot be attributed to it.
 *
 * Missing, ambiguous, incomplete, malformed or unverifiable evidence is a
 * failure to attribute, not an absence of work: the item blocks.
 */

SP_EXC_DECLARE(IncompleteEvidence);

/**
 * @brief Source of the timestamps the controller records.
 *
 * @param ctx  The pointer registered with the function.
 * @return Seconds since the epoch.
 */

typedef double (*local_supervisor_clock_fn)(void *ctx);

/**
 * @brief Waits between two polls.
 *
 * @param ctx      The pointer registered with the function.
 * @param seconds  How long to wait.
 * @return 0, or -1 with a pending error when the wait was interrupted.
 */

typedef int (*local_supervisor_sleep_fn)(void *ctx, double seconds);

/**
 * @brief Receives the controller's progress events.
 *
 * @param ctx    The pointer registered with the function.
 * @param event  Dict with "event", "item" and what the event adds.
 */

typedef void (*local_supervisor_log_fn)(void *ctx, const sp_val *event);

/**
 * @brief Tells a run whether the operator asked it to stop.
 *
 * @param ctx  The pointer registered with the function.
 * @return true to end the run with an explicit operator stop.
 */

typedef bool (*local_supervisor_stop_when_fn)(void *ctx);

/**
 * @brief Computes a stable identity of the plan, over its canonical JSON.
 *
 * Key order and whitespace are not part of what the operator wrote. The
 * fingerprint names the plan in the journal and in the state, so a restart
 * against another document is refused.
 *
 * @param plan  The plan document.
 * @return The SHA-256 of the canonical JSON, 64 hexadecimal digits.
 */

char *local_supervisor_plan_fingerprint(const sp_val *plan);

/**
 * @brief Checks the plan as the operator wrote it, before anything runs.
 *
 * A plan is finite and ordered, and each item carries one message and one
 * acceptance predicate. Anything the supervisor cannot run exactly is
 * refused here.
 *
 * @param plan  The decoded plan document.
 * @return The same plan; NULL with a pending error.
 * @exception PlanError when the plan is not runnable.
 */

sp_val *local_supervisor_validate_plan(sp_val *plan);

/**
 * @brief Gives the text one item sends.
 *
 * @param entry  The plan entry.
 * @return The item's message, preceded by "/budget N " when it sets max_tool_calls; NULL with
 *         a pending error.
 * @exception KeyError when the entry has no message.
 */

const char *local_supervisor_dispatched_message(const sp_val *entry);

/**
 * @brief Checks one acceptance predicate.
 *
 * @param position   1-based position of the item, for the message.
 * @param predicate  The item's "accepts" dict.
 * @return 0, or -1 with a pending error.
 * @exception PlanError when the kind is unknown or lacks what it needs.
 */

int local_supervisor_validate_predicate(int64_t position, const sp_val *predicate);

/**
 * @brief Reads and validates a plan file.
 *
 * @param path  The plan JSON document.
 * @return The plan; NULL with a pending error.
 * @exception PlanError when the file cannot be read, is not JSON or is not a runnable plan.
 */

sp_val *local_supervisor_load_plan(const char *path);

/**
 * @brief Judges an acceptance predicate against the evidence of one turn.
 *
 * Predicates refuse to judge on incomplete evidence, so an absence of
 * matches is never confused with data that was never read. These are
 * deterministic smoke checks: a string the model wrote is not proof of a
 * successful test, and a tool status of "ok" does not establish an exit code.
 *
 * @param predicate  The item's "accepts" dict.
 * @param evidence   Dict with "console", "tool_calls", "complete" and "audit_found".
 * @return A bool; NULL without a pending error for "manual", which waits for the operator
 *         (test sp_err()); NULL with one on failure.
 * @exception IncompleteEvidence when the evidence the predicate reads is not complete.
 * @exception PlanError when the kind is unknown.
 */

sp_val *local_supervisor_judge(const sp_val *predicate, const sp_val *evidence);

/**
 * @brief Validates a required terminal test against the turn's recorded calls.
 *
 * The answer is "pass" only when the call the plan named, by index or by
 * tool, was recorded with a zero exit code. A missing, malformed, truncated,
 * nonzero or unrecorded exit code is "fail".
 *
 * @param calls     List of the turn's recorded tool calls.
 * @param required  The plan's "requires" dict.
 * @return "pass" or "fail".
 */

const char *local_supervisor_recorded_exit_evidence(const sp_val *calls, const sp_val *required);

/**
 * @brief Gives the plan's explicit required-test requirement of an item.
 *
 * @param item  The plan entry.
 * @return Its "requires" dict, or NULL when it carries none.
 */

sp_val *local_supervisor_required_test_plan_entry(const sp_val *item);

/**
 * @brief Checks a "requires" block before anything runs.
 *
 * It names one tool call of the turn, by index or by tool name, whose
 * recorded result must carry a zero exit code.
 *
 * @param position  1-based position of the item, for the message.
 * @param requires  The block.
 * @return The same block; NULL with a pending error.
 * @exception PlanError when the block names no call or names it wrongly.
 */

sp_val *local_supervisor_validate_required(int64_t position, sp_val *requires_);

/**
 * @brief What the worker session looked like before the send.
 *
 * Captured before the intent is written and persisted with it, so a restart
 * can verify the turn it reviews instead of guessing.
 */

struct baseline {
	int64_t cursor;        /**< Console position; a later read stopping short: it changed. */
	int64_t messages_sent; /**< Submitted-turn counter; the dispatch advances it by one. */
	sp_val *identity;      /**< List: started, cwd, group. */
	sp_val *audits;        /**< List of the audit session ids the bridge already knew. */
	double captured_at;
	sp_val *turns_seen;    /**< Turns the bridge's tracker had opened; NULL when unreported. */
};

/**
 * @brief Allocates a baseline with empty lists and no turns_seen.
 *
 * @return The baseline.
 */

struct baseline *baseline_new(void);

/**
 * @brief Renders the baseline as it is persisted in the state.
 *
 * @param self  The baseline.
 * @return A dict; "turns_seen" is present only when it is known.
 */

sp_val *baseline_as_dict(const struct baseline *self);

/**
 * @brief Rebuilds a baseline from its persisted form.
 *
 * @param raw  The dict baseline_as_dict() wrote.
 * @return The baseline; NULL with a pending error.
 * @exception KeyError when "cursor", "messages_sent" or "captured_at" is missing.
 * @exception ValueError, TypeError when one of them is not a number.
 */

struct baseline *baseline_from_dict(const sp_val *raw);

/**
 * @brief Finds the session's record as the bridge lists it now.
 *
 * @param client   The bridge.
 * @param session  The worker session.
 * @return Its record; NULL without a pending error when the bridge has no such session (test
 *         sp_err()), NULL with one when the bridge call failed.
 */

sp_val *local_supervisor_find_session(struct client *client,
				      const char *session);

/**
 * @brief Captures the pre-dispatch state of the worker session.
 *
 * The session must exist and be idle: a turn already running belongs to
 * someone else's work, and dispatching into it cannot be attributed. The
 * cursor is the console length the bridge reports, not a replay of the
 * console.
 *
 * @param client   The bridge.
 * @param session  The worker session.
 * @return The baseline; NULL with a pending error.
 * @exception SupervisorError when the session is absent or not idle.
 */

struct baseline *local_supervisor_capture_baseline(struct client *client,
						   const char *session);

/**
 * @brief Reads one paged JSON bridge record to its end, or stops it as incomplete.
 *
 * Pages must strictly advance and add up to the reported total; a page that
 * stalls or a run of pages past the budget ends the read as incomplete
 * instead of presenting a partial record as the whole one.
 *
 * @param client     The bridge.
 * @param name       The bridge tool.
 * @param arguments  Its arguments; the cursor is added to a copy.
 * @param body       Receives the text read.
 * @param total      Receives the total the bridge reported, an int, or NULL when it gave none.
 * @param complete   Receives whether the record was read in full.
 * @return 0, or -1 with a pending error when a bridge call failed.
 */

int local_supervisor_read_pages(struct client *client, const char *name,
				const sp_val *arguments, char **body, sp_val **total,
				bool *complete);

/**
 * @brief What one dispatched turn produced, read through the bridge.
 *
 * Every part is attributed to exactly this turn. complete is true only when
 * every page read to its end and the console slice was not cut.
 */

struct local_supervisor_evidence {
	const char *session;
	const char *console;        /**< The slice from the baseline cursor. */
	sp_val *tool_calls;         /**< List of dicts: index, tool, status, result. */
	const char *audit_session;
	sp_val *task_id;            /**< As the audit recorded it. */
	const char *request;        /**< The recorded request of the turn. */
	const char *turn_outcome;
	const char *turn_reason;
	bool complete;
	bool truncated;
	const char *assistant_text; /**< The worker's own final text: a claim, never proof. */
};

/**
 * @brief Allocates an evidence record: no tool calls, incomplete, every text NULL.
 *
 * @return The evidence.
 */

struct local_supervisor_evidence *local_supervisor_evidence_new(void);

/**
 * @brief Renders the evidence as it is persisted: identifiers and counts, no text.
 *
 * @param self  The evidence.
 * @return A dict with "console_chars" and "tool_calls" as counts.
 */

sp_val *local_supervisor_evidence_as_dict(const struct local_supervisor_evidence *self);

/**
 * @brief Renders the evidence as the plain record a reviewer is given.
 *
 * The console slice, the recorded tool calls with the audit's own call
 * index, and the worker's final text. No plan, no baseline, no session
 * state beyond what the turn recorded.
 *
 * @param self  The evidence.
 * @return A dict.
 */

sp_val *local_supervisor_evidence_for_review(const struct local_supervisor_evidence *self);

/**
 * @brief Puts a dispatched message in the form the worker records it.
 *
 * A leading "/budget N " bounds the turn without being part of the recorded
 * request. Nothing else is stripped: a malformed prefix or an empty
 * remainder leaves the text untouched.
 *
 * @param message  The dispatched text.
 * @return The request without its budget prefix, or the message itself.
 */

const char *local_supervisor_canonical_request(const char *message);

/**
 * @brief Gives the audit's original task request, never a model-augmented prompt.
 *
 * A record that reports "original_request" is believed, even when it reports
 * it missing; an older record falls back to its last user message.
 *
 * @param record  One recorded session of a transcript.
 * @return The request, or NULL when the record holds none.
 */

const char *local_supervisor_recorded_request(const sp_val *record);

/**
 * @brief Arguments of local_supervisor_collect_evidence().
 *
 * Start from LOCAL_SUPERVISOR_COLLECT_EVIDENCE_OPTS_DEFAULTS.
 */

struct local_supervisor_collect_evidence_opts {
	int64_t console_chars;          /**< Bound of the console slice the predicates judge. */
	bool allow_attributed_abnormal; /**< Collect a known abnormal ending instead of raising. */
};

/**
 * @brief Default arguments of local_supervisor_collect_evidence().
 */

#define LOCAL_SUPERVISOR_COLLECT_EVIDENCE_OPTS_DEFAULTS { .console_chars = 20000 }

/**
 * @brief Collects the evidence of exactly one dispatched turn.
 *
 * The attribution is exact, and anything less blocks: the session must be
 * the one the baseline named, idle, with its counter and its tracker's turn
 * count advanced by exactly one and a calm, completed outcome; the console
 * is read from the baseline cursor in pages that must advance; the audit is
 * the one new id since the baseline, or the one known record carrying this
 * request; its transcript must record the message as the turn's request, and
 * its tool results are read in full.
 *
 * allow_attributed_abnormal only lets a caller collect a turn the bridge
 * attributed to a reason of local_supervisor_abnormal_reasons(): the checks
 * above still run in full and no pass gate is relaxed by it.
 *
 * @param client    The bridge.
 * @param session   The worker session.
 * @param baseline  The pre-dispatch state.
 * @param message   The text that was dispatched.
 * @param opts      NULL for the defaults.
 * @return The evidence; NULL with a pending error.
 * @exception IncompleteEvidence when the turn cannot be verified or its evidence attributed.
 */

struct local_supervisor_evidence *
local_supervisor_collect_evidence(struct client *client, const char *session,
				  const struct baseline *baseline, const char *message,
				  const struct local_supervisor_collect_evidence_opts *opts);

/**
 * @brief The interface a configured evaluator fills in.
 *
 * Without an evaluator the review is the plan's own predicate plus the
 * operator's --review.
 */

struct reviewer {
	local_supervisor_review_evaluate_fn evaluate; /**< NULL: no evaluator. */
	void *evaluate_ctx;
};

/**
 * @brief Wraps an evaluator.
 *
 * @param evaluate      The evaluator, or NULL for none.
 * @param evaluate_ctx  Passed to evaluate.
 * @return The reviewer.
 */

struct reviewer *reviewer_new(local_supervisor_review_evaluate_fn evaluate, void *evaluate_ctx);

/**
 * @brief Asks the evaluator and handles its answer conservatively.
 *
 * A failed evaluator answers "ambiguous" with the error's type, a malformed
 * verdict answers "ambiguous" too: the operator decides, the item never
 * passes on either. Only an interrupt is left pending.
 *
 * @param self      The reviewer.
 * @param plan      The operator's plan.
 * @param item      The plan entry under review.
 * @param evidence  The evidence dict, as local_supervisor_evidence_for_review() renders it.
 * @return The verdict dict, or NULL when there is no evaluator; NULL with a pending error only
 *         for an interrupt.
 * @exception KeyboardInterrupt when the evaluation was interrupted.
 */

sp_val *reviewer_verdict(struct reviewer *self, const sp_val *plan, const sp_val *item,
			 const sp_val *evidence);

/**
 * @brief The deterministic controller over one operator-authored plan.
 */

struct supervisor {
	struct client *client;
	struct journal *journal;
	sp_val *plan;
	const char *fingerprint;
	struct reviewer *reviewer;
	local_supervisor_review_repair_fn repair; /**< NULL: no retry is ever requested. */
	void *repair_ctx;
	local_supervisor_clock_fn clock;
	void *clock_ctx;
	local_supervisor_sleep_fn sleep;
	void *sleep_ctx;
	double poll_seconds; /**< At least 1. */
	local_supervisor_log_fn log;
	void *log_ctx;
	sp_val *state;       /**< The durable state document. */
};

/**
 * @brief Optional arguments of supervisor_new().
 *
 * Start from SUPERVISOR_NEW_OPTS_DEFAULTS.
 */

struct supervisor_new_opts {
	struct reviewer *reviewer; /**< NULL for a reviewer without evaluator. */
	local_supervisor_review_repair_fn repair; /**< NULL: no bounded recovery. */
	void *repair_ctx;
	local_supervisor_clock_fn clock; /**< NULL for the wall clock. */
	void *clock_ctx;
	local_supervisor_sleep_fn sleep; /**< NULL for a real, interruptible wait. */
	void *sleep_ctx;
	double poll_seconds;             /**< Raised to 1 when smaller. */
	local_supervisor_log_fn log;     /**< NULL to drop the events. */
	void *log_ctx;
};

/**
 * @brief Default optional arguments of supervisor_new().
 */

#define SUPERVISOR_NEW_OPTS_DEFAULTS { .poll_seconds = 5 }

/**
 * @brief Loads the persisted state of the plan, or starts a fresh one.
 *
 * A persisted item left in "intent" is the case the supervisor refuses to
 * guess at: the controller is blocked, once, for the operator.
 *
 * @param client   The bridge.
 * @param journal  The state directory, its lock already held.
 * @param plan     The validated plan.
 * @param opts     NULL for the defaults.
 * @return The supervisor; NULL with a pending error.
 * @exception SupervisorError when the state directory holds another plan.
 * @exception SupervisorLockError when the persisted state is unreadable.
 * @exception OSError when the state cannot be written.
 */

struct supervisor *supervisor_new(struct client *client, struct journal *journal,
				  sp_val *plan, const struct supervisor_new_opts *opts);

/**
 * @brief Summarises the run for the operator.
 *
 * @param self  The supervisor.
 * @return A dict: "controller", "plan_fingerprint" (16 digits), "session", "stop_reason" and
 *         "items" with each item's id, state, turn and expected_turn.
 */

sp_val *supervisor_status(const struct supervisor *self);

/**
 * @brief Advances the state machine by one decision.
 *
 * One call is one transition, never a whole item: dispatch, then wait, then
 * review, then the next item.
 *
 * @param self  The supervisor.
 * @return true when it moved; false when it did not, or with a pending error (test sp_err()).
 * @exception WatchError when the bridge refused a wait.
 * @exception OSError when the state cannot be written.
 * @exception KeyboardInterrupt when a wait was interrupted.
 */

bool supervisor_step(struct supervisor *self);

/**
 * @brief Optional arguments of supervisor_run().
 */

struct supervisor_run_opts {
	sp_val *max_steps; /**< Int bound on the steps taken; NULL for none. */
	local_supervisor_stop_when_fn stop_when; /**< Checked before every step; NULL for none. */
	void *stop_when_ctx;
};

/**
 * @brief Steps until the run ends, with bounded polling.
 *
 * Never a busy loop: a step that did not move is followed by a wait of
 * poll_seconds.
 *
 * @param self  The supervisor.
 * @param opts  NULL for an unbounded run.
 * @return The controller state the run ended in; NULL with a pending error.
 * @exception WatchError, OSError, KeyboardInterrupt as supervisor_step().
 */

const char *supervisor_run(struct supervisor *self, const struct supervisor_run_opts *opts);

/**
 * @brief Records an explicit stop, durably.
 *
 * @param self    The supervisor.
 * @param reason  The stop reason; NULL for LOCAL_SUPERVISOR_STOP_OPERATOR.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the state cannot be written.
 */

int supervisor_stop(struct supervisor *self, const char *reason);

/**
 * @brief Applies the operator's judgement to the item waiting for one.
 *
 * The run resumes: the controller is set running again.
 *
 * @param self    The supervisor.
 * @param accept  true passes the item, false fails it.
 * @return The id of the item judged; NULL with a pending error.
 * @exception SupervisorError when no item awaits the operator's review.
 */

const char *supervisor_review(struct supervisor *self, bool accept);

/**
 * @brief The bridge client with the two writes the supervisor makes.
 *
 * The watch client is read-only by design; this one adds "send" and "wait"
 * and leaves every other tool to it.
 */

struct bridge_client {
	struct client *client; /**< The watch client, its exchange replaced by this one's. */
};

/**
 * @brief Builds a client of the bridge at url.
 *
 * @param url    The bridge's MCP endpoint.
 * @param token  The bridge token.
 * @return The client; its client member is what supervisor_new() takes.
 */

struct bridge_client *bridge_client_new(const char *url, const char *token);

/**
 * @brief Calls one bridge tool.
 *
 * @param self       The client.
 * @param name       The tool; "send" and "wait" are sent as spear-supervisor.
 * @param arguments  Its arguments, a dict.
 * @return The tool's decoded JSON answer; NULL with a pending error.
 * @exception BridgeUnreachable when there is no answer or a server error.
 * @exception WatchError when the bridge refused, or answered something that is not JSON.
 * @exception JSONDecodeError when the tool's own text is not JSON.
 */

sp_val *bridge_client_call(struct bridge_client *self, const char *name,
			   const sp_val *arguments);

/**
 * @brief Renders a status for the terminal.
 *
 * @param status  A dict as supervisor_status() returns it.
 * @return One line each for the controller, the plan and the session, then one per item; NULL
 *         with a pending error.
 * @exception KeyError when the status lacks a field.
 */

char *local_supervisor_render_status(const sp_val *status);

/**
 * @brief Entry point of the spear-supervisor program.
 *
 * A SIGTERM during --run is recorded as an explicit operator stop; an
 * interrupt leaves the durable run resumable.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success (for --run: done or stopped), 1 on a failed or unfinished run, 2 for
 *         an unusable plan or reviewer configuration, 3 when a lock is held, 4 when the
 *         bridge is unreachable, 130 when interrupted.
 */

int local_supervisor_main(int argc, char **argv);

#endif
