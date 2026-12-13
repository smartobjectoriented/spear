/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * A local supervisor over a SPEAR session the bridge drives.
 *
 * An operator-controlled process that drives an explicit, finite plan one
 * item at a time through the authenticated loopback bridge, with a small
 * deterministic state machine (ready, intent, submitted, running, review,
 * then next, blocked or done). The durable intent is written before every
 * send, so an item is never dispatched twice; the evidence of a turn is
 * attributed to exactly the dispatched turn against a durable baseline, and
 * anything missing, ambiguous or unverifiable blocks instead of passing.
 * Nothing in the worker's output is authority.
 */

#include <math.h>
#include <signal.h>

#include <common/sp.h>
#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_http.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/agent/integration/agent_context.h>
#include <client/bridge/bridge_watch.h>
#include <client/supervisor/local_supervisor.h>
#include <client/supervisor/local_supervisor_store.h>

SP_EXC_DEFINE(PlanError, Exception);
SP_EXC_DEFINE(SupervisorError, Exception);
SP_EXC_DEFINE(IncompleteEvidence, Exception);

/**
 * @brief The controller states that end a run.
 *
 * @return "done", "blocked", "stopped", "waiting", in that order.
 */

const struct sp_strv *local_supervisor_run_ends(void)
{
	static struct sp_strv *ends;

	if (!ends)
		ends = sp_strv_of(LOCAL_SUPERVISOR_CTRL_DONE, LOCAL_SUPERVISOR_CTRL_BLOCKED,
				  LOCAL_SUPERVISOR_CTRL_STOPPED, LOCAL_SUPERVISOR_CTRL_WAITING,
				  NULL);

	return ends;
}

/**
 * @brief The terminal reasons of a known, attributable abnormal ending.
 *
 * Every reason the runtime can name except "completed" and "interrupted":
 * an interrupted turn is the ambiguous ending and is never collectable.
 *
 * @return The set of reason values.
 */

const struct sp_set *local_supervisor_abnormal_reasons(void)
{
	static struct sp_set *reasons;

	if (!reasons) {
		struct sp_set *built = sp_set_new();

		for (int reason = RUNTIME_TERMINAL_REASON_COMPLETED;
		     reason <= RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED; reason++) {
			const char *value = runtime_terminal_reason_str(static_cast<runtime_terminal_reason>(reason));

			if (!sp_streq(value, LOCAL_SUPERVISOR_REASON_COMPLETED) &&
			    !sp_streq(value, runtime_terminal_reason_str(
					      RUNTIME_TERMINAL_REASON_INTERRUPTED)))
				sp_set_add(built, value);
		}

		reasons = built;
	}

	return reasons;
}

/**
 * @brief The abnormal endings worth one scoped corrective attempt.
 *
 * A stall or a budget run out. A refusal, a model failure, a malformed turn
 * or a runtime failure is the operator's to decide.
 *
 * @return The set of reason values, a subset of local_supervisor_abnormal_reasons().
 */

const struct sp_set *local_supervisor_recoverable_reasons(void)
{
	static struct sp_set *reasons;

	if (!reasons)
		reasons = sp_set_of(
			runtime_terminal_reason_str(RUNTIME_TERMINAL_REASON_STALLED),
			runtime_terminal_reason_str(RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED),
			runtime_terminal_reason_str(RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED),
			runtime_terminal_reason_str(RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED),
			NULL);

	return reasons;
}

/**
 * @brief The tools that run a command and so record a terminal exit code.
 *
 * @return The set "bash", "terminal".
 */

const struct sp_set *local_supervisor_command_tools(void)
{
	static struct sp_set *tools;

	if (!tools)
		tools = sp_set_of("bash", "terminal", NULL);

	return tools;
}

/**
 * @brief Where the per-worker leases live: $SPEAR_STATE_DIR/supervisor-leases.
 *
 * One location for the machine, not the controller's own state directory.
 * The environment is read once, at the first call.
 *
 * @return The directory, under /state when SPEAR_STATE_DIR is unset.
 */

const char *local_supervisor_lease_root(void)
{
	static const char *root;

	if (!root)
		root = sp_path_div(sp_env_get("SPEAR_STATE_DIR", "/state"), "supervisor-leases",
				   NULL);

	return root;
}

/**
 * @brief Tells whether a value is a string holding exactly some text.
 *
 * @param value  Any value.
 * @param text   The text.
 * @return true when value is that string.
 */

static bool is_text(const sp_val *value, const char *text)
{
	return spv_is_str(value) && sp_streq(spv_as_str(value), text);
}

/**
 * @brief Tells whether a value is a string member of a set.
 *
 * @param value  Any value; a value that is not a string is never a member.
 * @param set    The set.
 * @return true when it is a member.
 */

static bool in_set(const sp_val *value, const struct sp_set *set)
{
	return spv_is_str(value) && sp_set_has(set, spv_as_str(value));
}

/**
 * @brief Converts a value to an integer as the int() constructor does.
 *
 * @param value  A number, a boolean or decimal text.
 * @param out    Receives the integer.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the text is not an integer, or the float is NaN.
 * @exception OverflowError when the float is infinite.
 * @exception TypeError when the value is None, a list or a dict.
 */

static int to_int(const sp_val *value, int64_t *out)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
	case SPV_INT:
		*out = spv_as_int(value, 0);

		return 0;
	case SPV_FLOAT:
		if (isnan(value->u.f))
			return SP_RAISE_INT(&ValueError, "cannot convert float NaN to integer");

		if (isinf(value->u.f))
			return SP_RAISE_INT(&OverflowError,
					    "cannot convert float infinity to integer");

		*out = (int64_t)value->u.f;

		return 0;
	case SPV_STR:
		*out = sp_to_int(spv_as_str(value));

		return sp_err() ? -1 : 0;
	case SPV_NONE:
		return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like "
				    "object or a real number, not 'NoneType'");
	default:
		return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like "
				    "object or a real number, not '%s'",
				    spv_is_list(value) ? "list" : "dict");
	}
}

/**
 * @brief Converts a value to an integer, a falsy value reading as 0.
 *
 * @param value  Any value.
 * @param out    Receives the integer.
 * @return 0, or -1 with a pending error, as to_int().
 */

static int int_or_zero(const sp_val *value, int64_t *out)
{
	if (!spv_truthy(value)) {
		*out = 0;

		return 0;
	}

	return to_int(value, out);
}

/**
 * @brief Converts a value to a float as the float() constructor does.
 *
 * @param value  A number, a boolean or decimal text.
 * @param out    Receives the float.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the text is not a number.
 * @exception TypeError when the value is None, a list or a dict.
 */

static int to_float(const sp_val *value, double *out)
{
	if (spv_is_number(value) || spv_is_bool(value)) {
		*out = spv_as_float(value, 0);

		return 0;
	}

	if (spv_is_str(value)) {
		*out = sp_to_float(spv_as_str(value));

		return sp_err() ? -1 : 0;
	}

	return SP_RAISE_INT(&TypeError, "float() argument must be a string or a real number");
}

/**
 * @brief Reads a value as text the way a truthiness test then str() would.
 *
 * @param value  Any value.
 * @return "" for a falsy value, else its text form.
 */

static char *text_or_empty(const sp_val *value)
{
	return spv_truthy(value) ? spv_to_str(value) : sp_strdup("");
}

/**
 * @brief Gives the list a value holds, or an empty one.
 *
 * @param value  Any value.
 * @return value when it is a list, else a new empty list.
 */

static sp_val *list_or_empty(const sp_val *value)
{
	return spv_is_list(value) ? (sp_val *)value : spv_list();
}

/**
 * @brief Gives the type name of the pending error and clears it.
 *
 * @return The name, e.g. "OSError".
 */

static const char *take_error_type(void)
{
	const char *name = sp_err_type()->name;

	sp_err_clear();

	return name;
}

/**
 * @brief Computes the exact submission identity of one dispatch's message.
 *
 * Stored in the durable state beside the attempt count, never in the
 * journal: a restart, and the review of a retry, can tell which text this
 * dispatch sent without the journal carrying the text.
 *
 * @param message  The text sent.
 * @return The SHA-256 of its UTF-8 bytes, in hexadecimal.
 */

static char *message_sha256(const char *message)
{
	return sp_sha256_hex(message);
}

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

char *local_supervisor_plan_fingerprint(const sp_val *plan)
{
	char *canonical = sp_json_dumps_ex(plan, SP_JSON_UNICODE | SP_JSON_SORT_KEYS |
					   SP_JSON_COMPACT, -1);

	return sp_sha256_hex(sp_or(canonical, ""));
}

/**
 * @brief Tells whether a value is an integer and not a boolean.
 *
 * @param value  Any value.
 * @return true for an integer.
 */

static bool is_strict_int(const sp_val *value)
{
	return spv_is_int(value);
}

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

sp_val *local_supervisor_validate_plan(sp_val *plan)
{
	const sp_val *session, *group, *items;

	if (!spv_is_dict(plan))
		return static_cast<sp_val*>(sp_raise(&PlanError, "the plan must be a JSON object"));

	session = spv_get(plan, "session");

	if (!spv_is_str(session) ||
	    !sp_re_fullmatch_p("^[A-Za-z0-9_.-]{1,128}$", 0, spv_as_str(session)))
		return static_cast<sp_val*>(sp_raise(&PlanError,
				"'session' must name the worker session (letters, digits, . _ -)"));

	group = spv_get(plan, "group");

	if (group && (!spv_is_str(group) || !*sp_strip(spv_as_str(group))))
		return static_cast<sp_val*>(sp_raise(&PlanError, "'group' must be a non-empty string or absent"));

	items = spv_get(plan, "items");

	if (!spv_is_list(items) || !spv_len(items))
		return static_cast<sp_val*>(sp_raise(&PlanError, "'items' must be a non-empty ordered list"));

	if (spv_len(items) > LOCAL_SUPERVISOR_MAX_PLAN_ITEMS)
		return static_cast<sp_val*>(sp_raise(&PlanError, "a plan holds at most %d items",
				LOCAL_SUPERVISOR_MAX_PLAN_ITEMS));

	for (size_t index = 0; index < spv_len(items); index++) {
		sp_val *item = spv_at(items, (int64_t)index);
		long long position = (long long)index + 1;
		const sp_val *message, *budget, *predicate, *attempts;
		sp_val *requires_;

		if (!spv_is_dict(item))
			return static_cast<sp_val*>(sp_raise(&PlanError, "item %lld must be an object", position));

		message = spv_get(item, "message");

		if (!spv_is_str(message) || !*sp_strip(spv_as_str(message)) ||
		    sp_cplen(spv_as_str(message)) > LOCAL_SUPERVISOR_MAX_MESSAGE_CHARS)
			return static_cast<sp_val*>(sp_raise(&PlanError, "item %lld: 'message' must be non-empty text "
					"of at most %d characters", position,
					LOCAL_SUPERVISOR_MAX_MESSAGE_CHARS));

		budget = spv_get(item, "max_tool_calls");

		if (budget && (!is_strict_int(budget) || spv_as_int(budget, 0) < 1))
			return static_cast<sp_val*>(sp_raise(&PlanError,
					"item %lld: 'max_tool_calls' must be a positive integer",
					position));

		predicate = spv_get(item, "accepts");

		if (!spv_is_dict(predicate))
			return static_cast<sp_val*>(sp_raise(&PlanError, "item %lld: 'accepts' must be an explicit "
					"acceptance predicate (see the module docstring)", position));

		if (local_supervisor_validate_predicate((int64_t)position, predicate) < 0)
			return NULL;

		/*
		 * An explicit, operator-authored requirement of terminal-test
		 * evidence, checked at load, never inferred.
		 */

		requires_ = spv_get(item, "requires");

		if (requires_ && !local_supervisor_validate_required((int64_t)position, requires_))
			return NULL;

		/*
		 * The optional attempt bound: the first dispatch plus at most two
		 * scoped repairs. Absent means 1, no retry; a boolean is not an
		 * integer here.
		 */

		attempts = spv_get(item, "max_attempts");

		if (attempts && (!is_strict_int(attempts) || spv_as_int(attempts, 0) < 1 ||
				 spv_as_int(attempts, 0) > LOCAL_SUPERVISOR_MAX_ITEM_ATTEMPTS))
			return static_cast<sp_val*>(sp_raise(&PlanError, "item %lld: 'max_attempts' must be an integer "
					"of at most %d", position,
					LOCAL_SUPERVISOR_MAX_ITEM_ATTEMPTS));
	}

	return plan;
}

/**
 * @brief Gives the text one item sends.
 *
 * @param entry  The plan entry.
 * @return The item's message, preceded by "/budget N " when it sets max_tool_calls; NULL with
 *         a pending error.
 * @exception KeyError when the entry has no message.
 */

const char *local_supervisor_dispatched_message(const sp_val *entry)
{
	const sp_val *budget = spv_get(entry, "max_tool_calls");

	if (!spv_has(entry, "message"))
		return static_cast<const char*>(sp_raise(&KeyError, "'message'"));

	if (spv_truthy(budget))
		return sp_fmt("/budget %s %s", spv_to_str(budget),
			      spv_to_str(spv_get(entry, "message")));

	return spv_to_str(spv_get(entry, "message"));
}

/**
 * @brief Checks one acceptance predicate.
 *
 * @param position   1-based position of the item, for the message.
 * @param predicate  The item's "accepts" dict.
 * @return 0, or -1 with a pending error.
 * @exception PlanError when the kind is unknown or lacks what it needs.
 */

int local_supervisor_validate_predicate(int64_t position, const sp_val *predicate)
{
	const sp_val *kind = spv_get(predicate, "kind");
	long long at = (long long)position;

	if (is_text(kind, "contains") || is_text(kind, "not_contains")) {
		const sp_val *needle = spv_get(predicate, "text");

		if (!spv_is_str(needle) || !*spv_as_str(needle))
			return SP_RAISE_INT(&PlanError, "item %lld: '%s' needs 'text'", at,
					    spv_as_str(kind));
	} else if (is_text(kind, "tool_calls_at_least")) {
		const sp_val *count = spv_get(predicate, "count");
		const sp_val *tool = spv_get(predicate, "tool");

		if (!is_strict_int(count) || spv_as_int(count, 0) < 1)
			return SP_RAISE_INT(&PlanError,
					    "item %lld: 'tool_calls_at_least' needs 'count' >= 1",
					    at);

		if (tool && (!spv_is_str(tool) || !*spv_as_str(tool)))
			return SP_RAISE_INT(&PlanError,
					    "item %lld: 'tool' must be a non-empty string or absent",
					    at);
	} else if (!is_text(kind, "tool_status_ok") && !is_text(kind, "manual")) {
		return SP_RAISE_INT(&PlanError, "item %lld: unknown acceptance predicate kind %s",
				    at, spv_repr(kind));
	}

	return 0;
}

/**
 * @brief Reads and validates a plan file.
 *
 * @param path  The plan JSON document.
 * @return The plan; NULL with a pending error.
 * @exception PlanError when the file cannot be read, is not JSON or is not a runnable plan.
 */

sp_val *local_supervisor_load_plan(const char *path)
{
	const char *why;
	sp_val *plan;
	char *text;

	text = sp_fs_read_text(path);

	if (!text) {
		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return NULL;

		why = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&PlanError, "cannot read the plan %s: %s", path, why));
	}

	plan = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		why = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&PlanError, "the plan %s is not JSON: %s", path, why));
	}

	return local_supervisor_validate_plan(plan);
}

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

sp_val *local_supervisor_judge(const sp_val *predicate, const sp_val *evidence)
{
	const sp_val *kind = spv_get(predicate, "kind");
	const char *console = spv_str_or(spv_get(evidence, "console"), "");
	bool complete = spv_truthy(spv_get(evidence, "complete"));
	const sp_val *calls = list_or_empty(spv_get(evidence, "tool_calls"));

	if (is_text(kind, "manual"))
		return NULL;

	if (is_text(kind, "contains")) {
		if (!complete)
			return static_cast<sp_val*>(sp_raise(&IncompleteEvidence, "contains needs complete evidence"));

		return spv_bool(sp_contains(console, spv_get_str(predicate, "text")));
	}

	if (is_text(kind, "not_contains")) {
		/*
		 * An absence of matches proves nothing about text that was never
		 * read; the evidence must be known-complete first.
		 */

		if (!complete)
			return static_cast<sp_val*>(sp_raise(&IncompleteEvidence, "not_contains needs complete evidence"));

		return spv_bool(!sp_contains(console, spv_get_str(predicate, "text")));
	}

	if (is_text(kind, "tool_calls_at_least")) {
		const sp_val *tool = spv_get(predicate, "tool");
		int64_t matching = 0;

		if (!spv_truthy(spv_get(evidence, "audit_found")))
			return static_cast<sp_val*>(sp_raise(&IncompleteEvidence, "no audit attributed to this turn"));

		/*
		 * A tool record that was not read in full is not the whole turn: a
		 * count taken from it is not the turn's count.
		 */

		if (!complete)
			return static_cast<sp_val*>(sp_raise(&IncompleteEvidence,
					"tool_calls_at_least needs the turn's tool record read in "
					"full: the audit's calls were not all read"));

		for (size_t i = 0; i < spv_len(calls); i++)
			if (!tool || spv_eq(spv_get(spv_at(calls, (int64_t)i), "tool"), tool))
				matching++;

		return spv_bool(matching >= spv_get_int(predicate, "count", 0));
	}

	if (is_text(kind, "tool_status_ok")) {
		if (!spv_truthy(spv_get(evidence, "audit_found")))
			return static_cast<sp_val*>(sp_raise(&IncompleteEvidence, "no audit attributed to this turn"));

		/* A record not read in full may hold a failed call this slice never saw. */

		if (!complete)
			return static_cast<sp_val*>(sp_raise(&IncompleteEvidence,
					"tool_status_ok needs the turn's tool record read in full: "
					"the audit's calls were not all read"));

		if (!spv_len(calls))
			return spv_bool(false);

		for (size_t i = 0; i < spv_len(calls); i++)
			if (!is_text(spv_get(spv_at(calls, (int64_t)i), "status"), "ok"))
				return spv_bool(false);

		return spv_bool(true);
	}

	return static_cast<sp_val*>(sp_raise(&PlanError, "unknown acceptance predicate kind %s", spv_repr(kind)));
}

/**
 * @brief Reads the terminal exit code the runtime recorded for one tool call.
 *
 * A command tool's result carries its exit code only when it was not 0: the
 * runtime appends "\n(exit N)" for a nonzero code and nothing for a zero
 * one. Only an "ok" call reads as a zero exit: an ok command tool without
 * the marker, or a marker that reads 0. A call that is not a command tool,
 * is not ok, or carries a marker that does not read as a whole code is
 * unknown, never a zero exit.
 *
 * @param call  The recorded call: "tool", "status", "result".
 * @param code  Receives the nonzero code, when the answer is "nonzero".
 * @return "ok", "nonzero" or "unknown".
 */

static const char *recorded_exit_code(const sp_val *call, int64_t *code)
{
	char *result, *tail;
	size_t digits = 0;
	ssize_t mark;

	if (!is_text(spv_get(call, "status"), "ok"))
		return "unknown";

	result = text_or_empty(spv_get(call, "result"));
	mark = sp_rfind(result, LOCAL_SUPERVISOR_RESULT_MARK);

	if (mark < 0) {
		/*
		 * The runtime records a nonzero exit only as the marker, so an ok
		 * command tool without one exited 0; another tool records no
		 * marker either, and a zero-exit requirement on it is not
		 * checkable.
		 */

		if (in_set(spv_get(call, "tool"), local_supervisor_command_tools()))
			return "ok";

		return "unknown";
	}

	tail = result + mark + strlen(LOCAL_SUPERVISOR_RESULT_MARK);

	while (tail[digits] >= '0' && tail[digits] <= '9' &&
	       digits < LOCAL_SUPERVISOR_RESULT_MARK_DIGITS)
		digits++;

	/* A marker that does not read as a whole code is not a recorded exit code. */

	if (!digits || tail[digits] != ')')
		return "unknown";

	*code = sp_to_int(sp_strndup(tail, digits));

	return *code == 0 ? "ok" : "nonzero";
}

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

const char *local_supervisor_recorded_exit_evidence(const sp_val *calls, const sp_val *required)
{
	const sp_val *index = spv_get(required, "call_index");
	const sp_val *tool = spv_get(required, "tool");
	const sp_val *call = NULL;
	const char *key;
	const sp_val *wanted;
	int64_t code = 0;

	if (index) {
		key = "index";
		wanted = index;
	} else if (tool) {
		key = "tool";
		wanted = tool;
	} else {
		/* A requirement naming no call has nothing deterministic to check. */

		return "fail";
	}

	for (size_t i = 0; i < spv_len(calls) && !call; i++)
		if (spv_eq(spv_get(spv_at(calls, (int64_t)i), key), wanted))
			call = spv_at(calls, (int64_t)i);

	if (!call)
		return "fail";

	return sp_streq(recorded_exit_code(call, &code), "ok") ? "pass" : "fail";
}

/**
 * @brief Gives the plan's explicit required-test requirement of an item.
 *
 * @param item  The plan entry.
 * @return Its "requires" dict, or NULL when it carries none.
 */

sp_val *local_supervisor_required_test_plan_entry(const sp_val *item)
{
	sp_val *requires_ = spv_get(item, "requires");

	return spv_is_dict(requires_) ? requires_ : NULL;
}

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

sp_val *local_supervisor_validate_required(int64_t position, sp_val *requires_)
{
	const sp_val *index, *tool;
	long long at = (long long)position;

	if (!spv_is_dict(requires_))
		return static_cast<sp_val*>(sp_raise(&PlanError, "item %lld: 'requires' must be an object", at));

	index = spv_get(requires_, "call_index");

	if (index && (!is_strict_int(index) || spv_as_int(index, 0) < 0))
		return static_cast<sp_val*>(sp_raise(&PlanError, "item %lld: 'call_index' must be a "
				"non-negative integer or absent", at));

	tool = spv_get(requires_, "tool");

	if (tool && (!spv_is_str(tool) || !*spv_as_str(tool)))
		return static_cast<sp_val*>(sp_raise(&PlanError, "item %lld: 'tool' must be a non-empty "
				"string or absent", at));

	if (!index && !tool)
		return static_cast<sp_val*>(sp_raise(&PlanError, "item %lld: 'requires' needs 'call_index' "
				"or 'tool': it must name the call it requires", at));

	return requires_;
}

/**
 * @brief Allocates a baseline with empty lists and no turns_seen.
 *
 * @return The baseline.
 */

struct baseline *baseline_new(void)
{
	struct baseline *self = SP_NEW(struct baseline);

	self->identity = spv_list();
	self->audits = spv_list();

	return self;
}

/**
 * @brief Renders the baseline as it is persisted in the state.
 *
 * @param self  The baseline.
 * @return A dict; "turns_seen" is present only when it is known.
 */

sp_val *baseline_as_dict(const struct baseline *self)
{
	sp_val *dict = spv_dict_of("cursor", spv_int(self->cursor),
				   "messages_sent", spv_int(self->messages_sent),
				   "identity", spv_copy(self->identity),
				   "audits", spv_copy(self->audits),
				   "captured_at", spv_float(self->captured_at), NULL);

	if (self->turns_seen)
		spv_set(dict, "turns_seen", self->turns_seen);

	return dict;
}

/**
 * @brief Rebuilds a baseline from its persisted form.
 *
 * @param raw  The dict baseline_as_dict() wrote.
 * @return The baseline; NULL with a pending error.
 * @exception KeyError when "cursor", "messages_sent" or "captured_at" is missing.
 * @exception ValueError, TypeError when one of them is not a number.
 */

struct baseline *baseline_from_dict(const sp_val *raw)
{
	struct baseline *self = baseline_new();
	static const char *const required[] = { "cursor", "messages_sent", "captured_at" };

	for (size_t i = 0; i < SP_ARRAY_LEN(required); i++)
		if (!spv_has(raw, required[i]))
			return static_cast<struct baseline*>(sp_raise(&KeyError, "%s", sp_repr(required[i])));

	if (to_int(spv_get(raw, "cursor"), &self->cursor) < 0 ||
	    to_int(spv_get(raw, "messages_sent"), &self->messages_sent) < 0)
		return NULL;

	self->identity = spv_copy(list_or_empty(spv_get(raw, "identity")));
	self->audits = spv_copy(list_or_empty(spv_get(raw, "audits")));

	if (to_float(spv_get(raw, "captured_at"), &self->captured_at) < 0)
		return NULL;

	self->turns_seen = spv_get(raw, "turns_seen");

	return self;
}

/**
 * @brief Finds one session's entry in a list_sessions answer.
 *
 * @param listed   The answer.
 * @param session  The session id.
 * @return The first matching entry, or NULL.
 */

static sp_val *session_entry(const sp_val *listed, const char *session)
{
	const sp_val *sessions = list_or_empty(spv_get(listed, "bridge_sessions"));

	for (size_t i = 0; i < spv_len(sessions); i++) {
		sp_val *entry = spv_at(sessions, (int64_t)i);

		if (is_text(spv_get(entry, "session"), session))
			return entry;
	}

	return NULL;
}

/**
 * @brief Lists the audit session ids of a list_sessions answer.
 *
 * @param listed  The answer.
 * @return The text of every truthy "audit_session", in the answer's order.
 */

static struct sp_strv *audit_ids(const sp_val *listed)
{
	const sp_val *audits = list_or_empty(spv_get(listed, "audit_sessions"));
	struct sp_strv *ids = sp_strv_new();

	for (size_t i = 0; i < spv_len(audits); i++) {
		const sp_val *audit = spv_get(spv_at(audits, (int64_t)i), "audit_session");

		if (spv_truthy(audit))
			sp_strv_push(ids, spv_to_str(audit));
	}

	return ids;
}

/**
 * @brief Gives the identity of a session entry: started, cwd, group.
 *
 * @param entry  The session entry.
 * @return A list of three strings.
 */

static sp_val *identity_of(const sp_val *entry)
{
	return spv_list_of(3, spv_str(text_or_empty(spv_get(entry, "started"))),
			   spv_str(text_or_empty(spv_get(entry, "cwd"))),
			   spv_str(text_or_empty(spv_get(entry, "group"))));
}

/**
 * @brief Finds the session's record as the bridge lists it now.
 *
 * @param client   The bridge.
 * @param session  The worker session.
 * @return Its record; NULL without a pending error when the bridge has no such session (test
 *         sp_err()), NULL with one when the bridge call failed.
 */

sp_val *local_supervisor_find_session(struct client *client, const char *session)
{
	sp_val *listed = client_call(client, "list_sessions", spv_dict());

	if (sp_err())
		return NULL;

	return session_entry(listed, session);
}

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

struct baseline *local_supervisor_capture_baseline(struct client *client, const char *session)
{
	struct baseline *baseline = baseline_new();
	const sp_val *turns_seen;
	sp_val *listed, *entry;
	char *state;
	int64_t turns;

	listed = client_call(client, "list_sessions", spv_dict());

	if (sp_err())
		return NULL;

	entry = session_entry(listed, session);

	if (!entry)
		return static_cast<struct baseline*>(sp_raise(&SupervisorError, "the bridge has no session %s", session));

	state = text_or_empty(spv_get(entry, "state"));

	if (!sp_streq(state, "idle"))
		return static_cast<struct baseline*>(sp_raise(&SupervisorError, "session %s is '%s', not idle: the supervisor "
				"dispatches into an idle worker only", session, state));

	baseline->audits = spv_from_strv(sp_strv_sorted(audit_ids(listed)));
	baseline->identity = identity_of(entry);
	turns_seen = spv_get(entry, "turns_seen");

	if (int_or_zero(spv_get(entry, "console_chars"), &baseline->cursor) < 0 ||
	    int_or_zero(spv_get(entry, "messages_sent"), &baseline->messages_sent) < 0)
		return NULL;

	baseline->captured_at = sp_time_now();

	if (turns_seen) {
		if (to_int(turns_seen, &turns) < 0)
			return NULL;

		baseline->turns_seen = spv_int(turns);
	}

	return baseline;
}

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
				bool *complete)
{
	struct sp_buf *pages = sp_buf_new();
	int64_t cursor = 0, spent = 0, next, count;

	*total = NULL;
	*complete = false;

	while (true) {
		sp_val *args, *page;

		if (spent >= LOCAL_SUPERVISOR_MAX_EVIDENCE_READS) {
			*body = sp_buf_str(pages);

			return 0;
		}

		args = spv_copy(arguments);
		spv_set_int(args, "cursor", cursor);
		page = client_call(client, name, args);

		if (sp_err())
			return -1;

		if (int_or_zero(spv_get(page, "cursor"), &next) < 0)
			return -1;

		if (spv_get(page, "total_chars")) {
			if (to_int(spv_get(page, "total_chars"), &count) < 0)
				return -1;

			*total = spv_int(count);
		}

		sp_buf_add(pages, spv_str_or(spv_get(page, "json"), ""));
		spent++;

		if (next <= cursor) {
			*body = sp_buf_str(pages);

			return 0;
		}

		cursor = next;

		if (!spv_truthy(spv_get(page, "more")))
			break;
	}

	*body = sp_buf_str(pages);

	/* The pages must add up to the total exactly: a short read is incomplete. */

	*complete = !*total || (int64_t)sp_cplen(*body) == spv_as_int(*total, 0);

	return 0;
}

/**
 * @brief Allocates an evidence record: no tool calls, incomplete, every text NULL.
 *
 * @return The evidence.
 */

struct local_supervisor_evidence *local_supervisor_evidence_new(void)
{
	struct local_supervisor_evidence *self = SP_NEW(struct local_supervisor_evidence);

	self->tool_calls = spv_list();

	return self;
}

/**
 * @brief Renders the evidence as it is persisted: identifiers and counts, no text.
 *
 * @param self  The evidence.
 * @return A dict with "console_chars" and "tool_calls" as counts.
 */

sp_val *local_supervisor_evidence_as_dict(const struct local_supervisor_evidence *self)
{
	return spv_dict_of("session", spv_str(self->session),
			   "console_chars", spv_int((int64_t)sp_cplen(sp_or(self->console, ""))),
			   "tool_calls", spv_int((int64_t)spv_len(self->tool_calls)),
			   "audit_session", spv_str(self->audit_session),
			   "task_id", self->task_id,
			   "turn_outcome", spv_str(self->turn_outcome),
			   "turn_reason", spv_str(self->turn_reason),
			   "complete", spv_bool(self->complete),
			   "truncated", spv_bool(self->truncated), NULL);
}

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

sp_val *local_supervisor_evidence_for_review(const struct local_supervisor_evidence *self)
{
	sp_val *calls = spv_list();

	for (size_t i = 0; i < spv_len(self->tool_calls); i++) {
		const sp_val *call = spv_at(self->tool_calls, (int64_t)i);

		spv_append(calls, spv_dict_of("index", spv_get(call, "index"),
					      "tool", spv_get(call, "tool"),
					      "status", spv_get(call, "status"),
					      "result", spv_get(call, "result"), NULL));
	}

	return spv_dict_of("console", spv_str(sp_or(self->console, "")),
			   "tool_calls", calls,
			   "assistant_text", spv_str(sp_or(self->assistant_text, "")),
			   "audit_session", spv_str(self->audit_session),
			   "turn_reason", spv_str(self->turn_reason),
			   "complete", spv_bool(self->complete),
			   "truncated", spv_bool(self->truncated), NULL);
}

/**
 * @brief Gives a conversation message's text, whether plain or made of blocks.
 *
 * @param content  A string, or a list of blocks whose "text" is joined.
 * @return The text; "" for anything else.
 */

static char *message_text(const sp_val *content)
{
	struct sp_strv *parts = sp_strv_new();

	if (spv_is_str(content))
		return sp_strdup(spv_as_str(content));

	for (size_t i = 0; spv_is_list(content) && i < spv_len(content); i++) {
		const sp_val *block = spv_at(content, (int64_t)i);

		if (spv_is_dict(block))
			sp_strv_push(parts, spv_str_or(spv_get(block, "text"), ""));
	}

	return sp_join("\n", parts);
}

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

const char *local_supervisor_canonical_request(const char *message)
{
	struct sp_strv *parts = sp_split_n(message, NULL, 2);
	int64_t budget;

	/*
	 * The chat's own parser consumes a leading "/budget N" and records the
	 * stripped request only; this mirrors it exactly.
	 */

	if (parts && parts->len == 3 && sp_streq(parts->items[0], "/budget") &&
	    sp_isdigit(parts->items[1]) && sp_parse_int(parts->items[1], &budget) && budget >= 1)
		return sp_strip(parts->items[2]);

	sp_err_clear();

	return message;
}

/**
 * @brief Gives the last text of a role in a recorded conversation.
 *
 * @param record  One recorded session.
 * @param role    "user" or "assistant".
 * @return The text of the role's last message, or NULL when it has none.
 */

static const char *last_text_of(const sp_val *record, const char *role)
{
	const sp_val *conversation = list_or_empty(spv_get(record, "conversation"));
	const char *found = NULL;

	for (size_t i = 0; i < spv_len(conversation); i++) {
		const sp_val *message = spv_at(conversation, (int64_t)i);

		if (spv_is_dict(message) && is_text(spv_get(message, "role"), role))
			found = message_text(spv_get(message, "content"));
	}

	return found;
}

/**
 * @brief Gives the audit's original task request, never a model-augmented prompt.
 *
 * A record that reports "original_request" is believed, even when it reports
 * it missing; an older record falls back to its last user message.
 *
 * @param record  One recorded session of a transcript.
 * @return The request, or NULL when the record holds none.
 */

const char *local_supervisor_recorded_request(const sp_val *record)
{
	/*
	 * An older bridge lacks original_request and its exact transcript
	 * comparison stays strict; a new one reporting it missing cannot fall
	 * back to a possibly augmented message.
	 */

	if (spv_has(record, "original_request")) {
		const sp_val *value = spv_get(record, "original_request");

		if (spv_is_str(value) && *sp_strip(spv_as_str(value)))
			return spv_as_str(value);

		return NULL;
	}

	return last_text_of(record, "user");
}

/**
 * @brief Decodes a paged record that must hold exactly one recorded session of an audit.
 *
 * @param text   The record's JSON.
 * @param audit  The audit id it must name.
 * @return The one session dict, or NULL when the text is not JSON or not that one session.
 */

static sp_val *one_session(const char *text, const char *audit)
{
	sp_val *records = sp_json_loads(text), *record;

	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	if (!spv_is_list(records) || spv_len(records) != 1)
		return NULL;

	record = spv_at(records, 0);

	if (!spv_is_dict(record) || !is_text(spv_get(record, "audit_session"), audit))
		return NULL;

	return record;
}

/**
 * @brief Gives an audit's last recorded user request, read in full by its exact id.
 *
 * A record that cannot be read reads as "not the turn's audit": conservative,
 * never a pass.
 *
 * @param client  The bridge.
 * @param audit   The audit id.
 * @param out     Receives the request, or NULL.
 * @return 0, or -1 with a pending error when a bridge call failed.
 */

static int last_request(struct client *client, const char *audit, const char **out)
{
	sp_val *total, *record;
	bool complete;
	char *text;

	*out = NULL;

	if (local_supervisor_read_pages(client, "transcript",
					spv_dict_of("audit_session", spv_str(audit), NULL), &text,
					&total, &complete) < 0)
		return -1;

	if (!complete)
		return 0;

	record = one_session(text, audit);

	if (record)
		*out = local_supervisor_recorded_request(record);

	return 0;
}

/**
 * @brief Verifies the session record against the baseline and reads how the turn ended.
 *
 * @param entry     The session's record now.
 * @param baseline  The pre-dispatch state.
 * @param allow     Whether a known abnormal ending may be collected.
 * @param outcome   Receives the outcome the bridge observed.
 * @param reason    Receives the terminal reason the bridge emitted.
 * @return 0, or -1 with a pending error.
 * @exception IncompleteEvidence when the dispatch cannot be verified as the turn that ended.
 */

static int verify_turn(const sp_val *entry, const struct baseline *baseline, bool allow,
		       const char **outcome, const char **reason)
{
	const sp_val *turns_seen, *last, *value;
	int64_t sent, turns, expected, turn;
	char *state;

	if (!spv_eq(identity_of(entry), baseline->identity))
		return SP_RAISE_INT(&IncompleteEvidence,
				    "the session is not the one the baseline named "
				    "(restarted or reconfigured)");

	if (int_or_zero(spv_get(entry, "messages_sent"), &sent) < 0)
		return -1;

	if (sent != baseline->messages_sent + 1)
		return SP_RAISE_INT(&IncompleteEvidence,
				    "messages_sent moved %lld -> %lld, not by exactly one: an "
				    "external send or a skipped turn",
				    (long long)baseline->messages_sent, (long long)sent);

	state = text_or_empty(spv_get(entry, "state"));

	if (!sp_streq(state, "idle"))
		return SP_RAISE_INT(&IncompleteEvidence, "the session ended the turn as '%s'",
				    state);

	/*
	 * An older bridge answers without the tracker's fields, and then the
	 * dispatch cannot be verified as the turn that ended: the item blocks
	 * rather than passing on an idle state alone.
	 */

	turns_seen = spv_get(entry, "turns_seen");

	if (!baseline->turns_seen || !turns_seen)
		return SP_RAISE_INT(&IncompleteEvidence,
				    "the bridge does not report its observed turn outcome "
				    "(an older bridge is running: restart it once with the "
				    "current checkout to load the additive describe() fields)");

	if (to_int(turns_seen, &turns) < 0 || to_int(baseline->turns_seen, &expected) < 0)
		return -1;

	expected++;

	if (turns != expected)
		return SP_RAISE_INT(&IncompleteEvidence,
				    "the tracker opened %s turns, the baseline recorded %s: the "
				    "dispatch is not the turn that ended", spv_to_str(turns_seen),
				    spv_to_str(baseline->turns_seen));

	last = spv_get(entry, "last_outcome");

	if (!spv_truthy(last) || !spv_is_dict(last))
		return SP_RAISE_INT(&IncompleteEvidence,
				    "the bridge recorded no finished-turn outcome for this "
				    "dispatch: the turn's end cannot be verified");

	*outcome = text_or_empty(spv_get(last, "outcome"));

	if (int_or_zero(spv_get(last, "turn"), &turn) < 0)
		return -1;

	if (turn != expected)
		return SP_RAISE_INT(&IncompleteEvidence,
				    "the finished turn is #%s, the dispatch is #%lld: stale or "
				    "wrong turn identity", spv_to_str(spv_get(last, "turn")),
				    (long long)expected);

	if (!sp_streq(*outcome, "idle"))
		return SP_RAISE_INT(&IncompleteEvidence,
				    "the bridge saw the turn end '%s', not calmly", *outcome);

	/*
	 * The bridge reports the terminal reason only for a fresh, unambiguous
	 * turn_end of the submitted turn: an absent field cannot say how the
	 * turn ended, and idle alone is not completed.
	 */

	if (!spv_has(entry, "last_terminal_reason"))
		return SP_RAISE_INT(&IncompleteEvidence,
				    "the bridge did not report the terminal reason of the turn: "
				    "no fresh, unambiguous turn_end was recorded for this "
				    "dispatch (an older bridge that lacks the field, a marker "
				    "never written, or one that was ambiguous all read the same "
				    "here); the item blocks rather than guessing how the turn "
				    "ended");

	value = spv_get(entry, "last_terminal_reason");

	/*
	 * The opt-in collects a fully attributed known abnormal ending; it never
	 * skips the attribution below, and only completed ever passes.
	 */

	if (!is_text(value, LOCAL_SUPERVISOR_REASON_COMPLETED) &&
	    !(allow && in_set(value, local_supervisor_abnormal_reasons())))
		return SP_RAISE_INT(&IncompleteEvidence,
				    "the turn ended with terminal reason '%s', not '%s': only a "
				    "completed turn may pass", spv_to_str(value),
				    LOCAL_SUPERVISOR_REASON_COMPLETED);

	*reason = spv_as_str(value);

	return 0;
}

/**
 * @brief Reads the console slice of the turn, from the baseline cursor.
 *
 * Pages must strictly advance. The bridge clamps a cursor past the end of
 * the text, so a first page that starts elsewhere than the baseline cursor
 * means the console shrank under the read; a stall means the same.
 *
 * @param client    The bridge.
 * @param session   The worker session.
 * @param baseline  The pre-dispatch state.
 * @param body      Receives the slice.
 * @param spent     Receives the number of pages read.
 * @return 0, or -1 with a pending error.
 * @exception IncompleteEvidence when the slice is not the turn's or ran past the budget.
 */

static int read_console(struct client *client, const char *session,
			const struct baseline *baseline, char **body, int64_t *spent)
{
	struct sp_buf *pages = sp_buf_new();
	int64_t cursor = baseline->cursor, next;

	*spent = 0;

	while (true) {
		const char *text;
		sp_val *page;

		if (*spent >= LOCAL_SUPERVISOR_MAX_EVIDENCE_READS)
			return SP_RAISE_INT(&IncompleteEvidence,
					    "the console read from the baseline cursor ran past its "
					    "page budget: the evidence is incomplete");

		page = client_call(client, "read_output",
				   spv_dict_of("session", spv_str(session),
					       "cursor", spv_int(cursor),
					       "max_chars", spv_int(BRIDGE_WATCH_PAGE), NULL));

		if (sp_err())
			return -1;

		text = spv_str_or(spv_get(page, "output"), "");

		if (int_or_zero(spv_get(page, "cursor"), &next) < 0)
			return -1;

		if (!*text && !spv_truthy(spv_get(page, "more"))) {
			if (cursor != next)
				return SP_RAISE_INT(&IncompleteEvidence,
						    "the console shrank under the baseline cursor: "
						    "the text changed under the read and the slice is "
						    "not the turn's");

			break;
		}

		if (next <= cursor)
			return SP_RAISE_INT(&IncompleteEvidence,
					    "the console read from the baseline cursor stalled: the "
					    "text changed under the read");

		if (*spent == 0 && cursor != baseline->cursor)
			return SP_RAISE_INT(&IncompleteEvidence,
					    "the console shrank under the baseline cursor: the text "
					    "changed under the read and the slice is not the turn's");

		sp_buf_add(pages, text);
		(*spent)++;
		cursor = next;

		if (!spv_truthy(spv_get(page, "more")))
			break;
	}

	*body = sp_buf_str(pages);

	return 0;
}

/**
 * @brief Attributes the turn's audit by change against the baseline, never by "newest".
 *
 * Exactly one new audit id is the turn's; with none new, the one known
 * record whose transcript now records this dispatch as its request is.
 * Zero or several candidates is ambiguous.
 *
 * @param client    The bridge.
 * @param baseline  The pre-dispatch state.
 * @param message   The dispatched text.
 * @return The audit id; NULL with a pending error.
 * @exception IncompleteEvidence when the attribution is not exactly one candidate.
 */

static const char *attribute_audit(struct client *client, const struct baseline *baseline,
				   const char *message)
{
	struct sp_strv *known = spv_to_strv(baseline->audits);
	struct sp_set *seen = sp_set_from_strv(known);
	struct sp_strv *fresh = sp_strv_new();
	struct sp_strv *carrying = sp_strv_new();
	struct sp_strv *current;
	sp_val *listed;

	listed = client_call(client, "list_sessions", spv_dict());

	if (sp_err())
		return NULL;

	current = sp_strv_unique(audit_ids(listed));

	for (size_t i = 0; i < current->len; i++)
		if (!sp_set_has(seen, current->items[i]))
			sp_strv_push(fresh, current->items[i]);

	sp_strv_sort(fresh);

	if (fresh->len == 1)
		return fresh->items[0];

	if (fresh->len > 1)
		return static_cast<const char*>(sp_raise(&IncompleteEvidence, "audit attribution found %zu new audit "
				"sessions (%s); exactly one is required", fresh->len,
				sp_join(", ", fresh)));

	/* The worker records the request without its budget prefix: compare canonically. */

	for (size_t i = 0; i < known->len; i++) {
		const char *request;

		if (last_request(client, known->items[i], &request) < 0)
			return NULL;

		if (request && sp_streq(local_supervisor_canonical_request(message),
					local_supervisor_canonical_request(request)))
			sp_strv_push(carrying, known->items[i]);
	}

	if (carrying->len != 1)
		return static_cast<const char*>(sp_raise(&IncompleteEvidence, "audit attribution found no new audit "
				"session and %zu known records carrying this request; exactly one "
				"candidate is required", carrying->len));

	return carrying->items[0];
}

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
				  const struct local_supervisor_collect_evidence_opts *opts)
{
	static const struct local_supervisor_collect_evidence_opts defaults =
		LOCAL_SUPERVISOR_COLLECT_EVIDENCE_OPTS_DEFAULTS;
	struct local_supervisor_evidence *evidence = local_supervisor_evidence_new();
	const char *outcome = NULL, *reason = NULL, *audit_id, *request;
	sp_val *entry, *total, *entry_record, *calls_record, *task_id, *raw_calls;
	char *body, *transcript_text, *calls_text;
	bool transcript_complete, calls_complete;
	int64_t spent;

	if (!opts)
		opts = &defaults;

	entry = local_supervisor_find_session(client, session);

	if (sp_err())
		return NULL;

	if (!entry)
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence, "the bridge has no session %s", session));

	if (verify_turn(entry, baseline, opts->allow_attributed_abnormal, &outcome, &reason) < 0)
		return NULL;

	if (read_console(client, session, baseline, &body, &spent) < 0)
		return NULL;

	/*
	 * A cut slice is incomplete evidence: the console-reading predicates
	 * refuse to judge on it, so an absence of matches is never an accident
	 * of the bound.
	 */

	if ((int64_t)sp_cplen(body) > opts->console_chars) {
		body = sp_cpslice(body, -opts->console_chars, INT64_MAX);
		evidence->truncated = true;
		evidence->complete = false;
	} else {
		evidence->truncated = false;
		evidence->complete = spent > 0 || !*body;
	}

	audit_id = attribute_audit(client, baseline, message);

	if (!audit_id)
		return NULL;

	/* The correlation: the audit's transcript must record this message as its request. */

	if (local_supervisor_read_pages(client, "transcript",
					spv_dict_of("audit_session", spv_str(audit_id), NULL),
					&transcript_text, &total, &transcript_complete) < 0)
		return NULL;

	if (!transcript_complete)
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence, "the transcript of %s could not be read in full",
				audit_id));

	entry_record = sp_json_loads(transcript_text);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence, "the transcript of %s is not JSON", audit_id));
	}

	if (!spv_is_list(entry_record) || spv_len(entry_record) != 1 ||
	    !spv_is_dict(spv_at(entry_record, 0)))
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence,
				"the transcript of %s is not one recorded session", audit_id));

	entry_record = spv_at(entry_record, 0);

	if (!is_text(spv_get(entry_record, "audit_session"), audit_id))
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence,
				"the transcript's audit id is not the one attributed"));

	request = local_supervisor_recorded_request(entry_record);

	if (!request || !sp_streq(local_supervisor_canonical_request(message),
				  local_supervisor_canonical_request(request)))
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence,
				"the dispatched message is not the recorded request of %s", audit_id));

	/* The tool calls, from that one audit id only. */

	if (local_supervisor_read_pages(client, "tool_results",
					spv_dict_of("audit_session", spv_str(audit_id), NULL),
					&calls_text, &total, &calls_complete) < 0)
		return NULL;

	if (!calls_complete)
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence, "tool_results of %s could not be read in full",
				audit_id));

	calls_record = sp_json_loads(calls_text);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence, "tool_results of %s is not JSON", audit_id));
	}

	if (!spv_is_list(calls_record) || spv_len(calls_record) != 1 ||
	    !spv_is_dict(spv_at(calls_record, 0)) ||
	    !is_text(spv_get(spv_at(calls_record, 0), "audit_session"), audit_id))
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence, "tool_results of %s is not one recorded session",
				audit_id));

	calls_record = spv_at(calls_record, 0);
	task_id = spv_get(calls_record, "task_id");

	if (!spv_truthy(task_id) || !spv_eq(task_id, spv_get(entry_record, "task_id")))
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence, "task identity mismatch in %s", audit_id));

	if (spv_truthy(spv_get(calls_record, "in_flight")))
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&IncompleteEvidence, "the audit %s still records work in flight",
				audit_id));

	/*
	 * The calls as the reviewer sees them: the audit's own index, name,
	 * status and recorded result. A status of "ok" is not proof; the index
	 * is what a required test names.
	 */

	raw_calls = list_or_empty(spv_get(calls_record, "calls"));

	for (size_t i = 0; i < spv_len(raw_calls); i++) {
		const sp_val *call = spv_at(raw_calls, (int64_t)i);

		if (spv_is_dict(call))
			spv_append(evidence->tool_calls,
				   spv_dict_of("index", spv_get(call, "index"),
					       "tool", spv_get(call, "tool"),
					       "status", spv_get(call, "status"),
					       "result", spv_get(call, "result"), NULL));
	}

	evidence->session = session;
	evidence->console = body;
	evidence->audit_session = audit_id;
	evidence->task_id = task_id;
	evidence->request = request;
	evidence->turn_outcome = outcome;
	evidence->turn_reason = reason;

	/* The worker's own final text, from the same audit: a claim, never proof. */

	evidence->assistant_text = last_text_of(entry_record, "assistant");

	return evidence;
}

/**
 * @brief Wraps an evaluator.
 *
 * @param evaluate      The evaluator, or NULL for none.
 * @param evaluate_ctx  Passed to evaluate.
 * @return The reviewer.
 */

struct reviewer *reviewer_new(local_supervisor_review_evaluate_fn evaluate, void *evaluate_ctx)
{
	struct reviewer *self = SP_NEW(struct reviewer);

	self->evaluate = evaluate;
	self->evaluate_ctx = evaluate_ctx;

	return self;
}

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
			 const sp_val *evidence)
{
	const sp_val *value;
	sp_val *verdict;

	if (!self->evaluate)
		return NULL;

	verdict = self->evaluate(self->evaluate_ctx, plan, item, evidence);

	if (sp_err()) {
		/*
		 * A failed evaluator is not a pass and not a fail: the operator
		 * decides. The error is named by its type only.
		 */

		if (!sp_err_is(&Exception))
			return NULL;

		return spv_dict_of("verdict", spv_str("ambiguous"), "reviewer", spv_str("error"),
				   "error_type", spv_str(take_error_type()), NULL);
	}

	value = spv_get(verdict, "verdict");

	if (!spv_is_dict(verdict) ||
	    !(is_text(value, "pass") || is_text(value, "fail") || is_text(value, "ambiguous")))
		return spv_dict_of("verdict", spv_str("ambiguous"), "reviewer",
				   spv_str("malformed"), NULL);

	return verdict;
}

/**
 * @brief Reads the controller's clock.
 *
 * @param self  The supervisor.
 * @return Seconds since the epoch.
 */

static double now(const struct supervisor *self)
{
	return self->clock ? self->clock(self->clock_ctx) : sp_time_now();
}

/**
 * @brief Waits between two polls, through the configured sleeper.
 *
 * @param self     The supervisor.
 * @param seconds  How long.
 * @return 0, or -1 with a pending error when the wait was interrupted.
 */

static int pause_for(struct supervisor *self, double seconds)
{
	if (self->sleep)
		return self->sleep(self->sleep_ctx, seconds);

	return sp_time_sleep(seconds);
}

/**
 * @brief Hands a progress event to the configured log.
 *
 * @param self   The supervisor.
 * @param event  The event dict.
 */

static void log_event(struct supervisor *self, sp_val *event)
{
	if (self->log)
		self->log(self->log_ctx, event);
}

/**
 * @brief Appends one step to the journal.
 *
 * @param self   The supervisor.
 * @param event  The event dict.
 * @return 0, or -1 with a pending error.
 */

static int record(struct supervisor *self, sp_val *event)
{
	return journal_record(self->journal, event);
}

/**
 * @brief Builds the id of the item at a position of the plan.
 *
 * Stable across restarts: the position in the operator's plan fixes it.
 *
 * @param index  0-based position.
 * @return "item-0001" for the first item.
 */

static char *item_id(int64_t index)
{
	return sp_fmt("item-%04lld", (long long)(index + 1));
}

/**
 * @brief Gives the item list of the state.
 *
 * @param self  The supervisor.
 * @return The list of item dicts.
 */

static sp_val *state_items(const struct supervisor *self)
{
	return list_or_empty(spv_get(self->state, "items"));
}

/**
 * @brief Loads the persisted state of the plan, or starts and saves a fresh one.
 *
 * A persisted "intent" is the case the supervisor refuses to guess at: the
 * send may or may not have reached the worker. The run blocks for the
 * operator, recorded once, on the first load that sees it.
 *
 * @param self  The supervisor, its plan and journal set.
 * @return The state; NULL with a pending error.
 * @exception SupervisorError when the state holds another plan.
 */

static sp_val *load_or_start(struct supervisor *self)
{
	const sp_val *plan_items = spv_get(self->plan, "items");
	sp_val *persisted, *items, *fresh;

	persisted = journal_load(self->journal);

	if (sp_err())
		return NULL;

	if (!persisted) {
		items = spv_list();

		for (size_t index = 0; index < spv_len(plan_items); index++)
			spv_append(items, spv_dict_of("index", spv_int((int64_t)index),
						      "id", spv_str(item_id((int64_t)index)),
						      "state", spv_str(LOCAL_SUPERVISOR_ITEM_READY),
						      "turn", NULL, "dispatched_at", NULL,
						      "finished_at", NULL, "verdict", NULL, NULL));

		fresh = spv_dict_of("schema_version", spv_int(LOCAL_SUPERVISOR_SCHEMA_VERSION),
				    "plan_fingerprint", spv_str(self->fingerprint),
				    "controller", spv_str(LOCAL_SUPERVISOR_CTRL_IDLE),
				    "session", spv_get(self->plan, "session"),
				    "stop_reason", NULL, "items", items, NULL);

		if (journal_save(self->journal, fresh) < 0)
			return NULL;

		if (record(self, spv_dict_of("event", spv_str("plan_loaded"),
					     "fingerprint", spv_str(self->fingerprint),
					     "items", spv_int((int64_t)spv_len(items)), NULL)) < 0)
			return NULL;

		return fresh;
	}

	if (!is_text(spv_get(persisted, "plan_fingerprint"), self->fingerprint))
		return static_cast<sp_val*>(sp_raise(&SupervisorError, "the state directory holds a different plan: "
				"clear it, or run the plan it was started with"));

	items = list_or_empty(spv_get(persisted, "items"));

	if (spv_len(items) != spv_len(plan_items))
		return static_cast<sp_val*>(sp_raise(&SupervisorError, "the state directory holds a plan of a different "
				"length: clear it, or run the plan it was started with"));

	for (size_t i = 0; i < spv_len(items); i++) {
		sp_val *item = spv_at(items, (int64_t)i);

		if (!is_text(spv_get(item, "state"), LOCAL_SUPERVISOR_ITEM_INTENT) ||
		    spv_truthy(spv_get(item, "blocked_noted")))
			continue;

		spv_set_bool(item, "blocked_noted", true);
		spv_set_str(persisted, "controller", LOCAL_SUPERVISOR_CTRL_BLOCKED);
		spv_set_str(persisted, "stop_reason", LOCAL_SUPERVISOR_STOP_UNRECONCILABLE);

		if (journal_save(self->journal, persisted) < 0)
			return NULL;

		if (record(self, spv_dict_of("event", spv_str("unreconcilable_intent"),
					     "item", spv_get(item, "id"),
					     "at", spv_float(now(self)), NULL)) < 0)
			return NULL;
	}

	return persisted;
}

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
				  sp_val *plan, const struct supervisor_new_opts *opts)
{
	static const struct supervisor_new_opts defaults = SUPERVISOR_NEW_OPTS_DEFAULTS;
	struct supervisor *self = SP_NEW(struct supervisor);

	if (!opts)
		opts = &defaults;

	self->client = client;
	self->journal = journal;
	self->plan = plan;
	self->fingerprint = local_supervisor_plan_fingerprint(plan);
	self->reviewer = opts->reviewer ? opts->reviewer : reviewer_new(NULL, NULL);

	/*
	 * The repair callback's answer is untrusted data: it is appended to the
	 * operator's own item message under a marker and bounded here, and never
	 * changes the objective, the predicate, the requirements or the budget.
	 */

	self->repair = opts->repair;
	self->repair_ctx = opts->repair_ctx;
	self->clock = opts->clock;
	self->clock_ctx = opts->clock_ctx;
	self->sleep = opts->sleep;
	self->sleep_ctx = opts->sleep_ctx;
	self->poll_seconds = opts->poll_seconds > 1.0 ? opts->poll_seconds : 1.0;
	self->log = opts->log;
	self->log_ctx = opts->log_ctx;
	self->state = load_or_start(self);

	return self->state ? self : NULL;
}

/**
 * @brief Gives the item currently in flight: between "intent" and "review".
 *
 * While one sits there, no other item may be dispatched.
 *
 * @param self  The supervisor.
 * @return The item dict, or NULL.
 */

static sp_val *open_item(struct supervisor *self)
{
	sp_val *items = state_items(self);

	for (size_t i = 0; i < spv_len(items); i++) {
		sp_val *item = spv_at(items, (int64_t)i);
		const sp_val *state = spv_get(item, "state");

		if (is_text(state, LOCAL_SUPERVISOR_ITEM_INTENT) ||
		    is_text(state, LOCAL_SUPERVISOR_ITEM_SUBMITTED) ||
		    is_text(state, LOCAL_SUPERVISOR_ITEM_RUNNING) ||
		    is_text(state, LOCAL_SUPERVISOR_ITEM_REVIEW))
			return item;
	}

	return NULL;
}

/**
 * @brief Gives the first item ready to be dispatched.
 *
 * @param self  The supervisor.
 * @return The item dict, or NULL.
 */

static sp_val *next_ready(struct supervisor *self)
{
	sp_val *items = state_items(self);

	for (size_t i = 0; i < spv_len(items); i++)
		if (is_text(spv_get(spv_at(items, (int64_t)i), "state"),
			    LOCAL_SUPERVISOR_ITEM_READY))
			return spv_at(items, (int64_t)i);

	return NULL;
}

/**
 * @brief Changes fields of the state and saves it.
 *
 * @param self     The supervisor.
 * @param changes  Dict of the fields to set.
 * @return 0, or -1 with a pending error.
 */

static int save_state(struct supervisor *self, const sp_val *changes)
{
	spv_update(self->state, changes);

	return journal_save(self->journal, self->state);
}

/**
 * @brief Sets the controller state, and the stop reason when one is given.
 *
 * @param self        The supervisor.
 * @param controller  The controller state.
 * @param reason      The stop reason, or NULL to leave it.
 * @return 0, or -1 with a pending error.
 */

static int save_controller(struct supervisor *self, const char *controller, const char *reason)
{
	sp_val *changes = spv_dict_of("controller", spv_str(controller), NULL);

	if (reason)
		spv_set_str(changes, "stop_reason", reason);

	return save_state(self, changes);
}

/**
 * @brief Moves an item to a state, saves, and journals the transition.
 *
 * The journal names ids, states and counts only: never the baseline, the
 * attempt history, a message or a corrective instruction, and of a verdict
 * dict only its verdict, reviewer and reason.
 *
 * @param self   The supervisor.
 * @param item   The item dict.
 * @param state  The new state.
 * @param extra  Dict of fields set with it; NULL for none.
 * @return 0, or -1 with a pending error.
 */

static int transition(struct supervisor *self, sp_val *item, const char *state,
		      const sp_val *extra)
{
	static const char *const verdict_keys[] = { "verdict", "reviewer", "reason" };
	struct sp_strv *keys = extra ? spv_keys(extra) : sp_strv_new();
	sp_val *journal;

	spv_set_str(item, "state", state);

	if (extra)
		spv_update(item, extra);

	if (journal_save(self->journal, self->state) < 0)
		return -1;

	journal = spv_dict_of("event", spv_str("item_state"), "item", spv_get(item, "id"),
			      "state", spv_str(state), "at", spv_float(now(self)), NULL);

	for (size_t i = 0; i < keys->len; i++) {
		const char *key = keys->items[i];
		sp_val *value = spv_get(extra, key);

		if (sp_streq(key, "baseline") || sp_streq(key, "attempts") ||
		    sp_streq(key, "dispatched_message") || sp_streq(key, "repair_instruction"))
			continue;

		if (sp_streq(key, "verdict") && spv_is_dict(value)) {
			sp_val *kept = spv_dict();

			for (size_t j = 0; j < SP_ARRAY_LEN(verdict_keys); j++)
				if (spv_get(value, verdict_keys[j]))
					spv_set(kept, verdict_keys[j],
						spv_get(value, verdict_keys[j]));

			spv_set(journal, key, kept);
		} else {
			spv_set(journal, key, value);
		}
	}

	return record(self, journal);
}

/**
 * @brief Ends the run for the operator: blocked, durably, with a reason.
 *
 * @param self    The supervisor.
 * @param reason  Why.
 * @return 0, or -1 with a pending error.
 */

static int park(struct supervisor *self, const char *reason)
{
	if (save_controller(self, LOCAL_SUPERVISOR_CTRL_BLOCKED, reason) < 0)
		return -1;

	return record(self, spv_dict_of("event", spv_str("blocked"), "reason", spv_str(reason),
					"at", spv_float(now(self)), NULL));
}

/**
 * @brief Journals an event naming an item and the time.
 *
 * @param self   The supervisor.
 * @param event  The event name.
 * @param item   The item dict.
 * @param more   Dict of further fields placed before "at"; NULL for none.
 * @return 0, or -1 with a pending error.
 */

static int record_item(struct supervisor *self, const char *event, const sp_val *item,
		       const sp_val *more)
{
	sp_val *line = spv_dict_of("event", spv_str(event), "item", spv_get(item, "id"), NULL);

	if (more)
		spv_update(line, more);

	spv_set_float(line, "at", now(self));

	return record(self, line);
}

/**
 * @brief Blocks an item whose worker exited, and parks the run.
 *
 * @param self  The supervisor.
 * @param item  The item dict.
 * @return 0, or -1 with a pending error.
 */

static int block_exited(struct supervisor *self, sp_val *item)
{
	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_BLOCKED,
		       spv_dict_of("reason", spv_str(LOCAL_SUPERVISOR_REASON_WORKER_EXITED),
				   NULL)) < 0)
		return -1;

	return park(self, LOCAL_SUPERVISOR_REASON_WORKER_EXITED);
}

/**
 * @brief Summarises the run for the operator.
 *
 * @param self  The supervisor.
 * @return A dict: "controller", "plan_fingerprint" (16 digits), "session", "stop_reason" and
 *         "items" with each item's id, state, turn and expected_turn.
 */

sp_val *supervisor_status(const struct supervisor *self)
{
	sp_val *items = spv_list();
	const sp_val *state_list = state_items(self);

	for (size_t i = 0; i < spv_len(state_list); i++) {
		const sp_val *item = spv_at(state_list, (int64_t)i);

		spv_append(items, spv_dict_of("id", spv_get(item, "id"),
					      "state", spv_get(item, "state"),
					      "turn", spv_get(item, "turn"),
					      "expected_turn", spv_get(item, "expected_turn"),
					      NULL));
	}

	return spv_dict_of("controller", spv_get(self->state, "controller"),
			   "plan_fingerprint", spv_str(sp_slice(self->fingerprint, 0, 16)),
			   "session", spv_get(self->state, "session"),
			   "stop_reason", spv_get(self->state, "stop_reason"),
			   "items", items, NULL);
}

/**
 * @brief Gives the plan entry of a state item.
 *
 * @param self  The supervisor.
 * @param item  The state item.
 * @return The plan's item dict.
 */

static sp_val *plan_entry(const struct supervisor *self, const sp_val *item)
{
	return spv_at(spv_get(self->plan, "items"), spv_get_int(item, "index", 0));
}

/**
 * @brief Gives the attempt bound of a plan entry.
 *
 * @param entry  The plan's item dict.
 * @return Its max_attempts, 1 when it has none.
 */

static int64_t max_attempts_of(const sp_val *entry)
{
	const sp_val *value = spv_get(entry, "max_attempts");

	return spv_truthy(value) ? spv_as_int(value, 1) : 1;
}

/**
 * @brief Gives the attempt number recorded on a state item.
 *
 * @param item  The state item.
 * @return Its "attempt", 1 when it has none.
 */

static int64_t attempt_of(const sp_val *item)
{
	const sp_val *value = spv_get(item, "attempt");

	return spv_truthy(value) ? spv_as_int(value, 1) : 1;
}

/**
 * @brief Tells whether any attempt record carries a message hash.
 *
 * @param attempts  List of attempt dicts.
 * @param sha       The hash.
 * @return true when one does.
 */

static bool sent_before(const sp_val *attempts, const char *sha)
{
	for (size_t i = 0; i < spv_len(attempts); i++)
		if (is_text(spv_get(spv_at(attempts, (int64_t)i), "message_sha256"), sha))
			return true;

	return false;
}

/**
 * @brief Fails an item for an unusable recovery, before any send, and parks.
 *
 * @param self     The supervisor.
 * @param item     The item dict.
 * @param why      The dispatch_refused reason.
 * @param attempt  The attempt count to record.
 * @return true, or false with a pending error.
 */

static bool refuse_dispatch(struct supervisor *self, sp_val *item, const char *why,
			    int64_t attempt)
{
	if (record_item(self, "dispatch_refused", item,
			spv_dict_of("reason", spv_str(why), NULL)) < 0)
		return false;

	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_FAILED,
		       spv_dict_of("verdict", spv_dict_of(
					   "kind", spv_str("recovery"),
					   "result", spv_str(LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE),
					   "attempt", spv_int(attempt), NULL), NULL)) < 0)
		return false;

	return park(self, LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE) == 0;
}

/**
 * @brief The one and only send of one item: baseline, intent, then the send.
 *
 * The durable baseline is captured and written with the intent, before the
 * send. A crash between the intent and the acknowledgement leaves the item
 * in "intent", which a restart refuses to resend. A retry is dispatchable
 * only with a consistent authorization; the same text is never sent twice.
 *
 * @param self  The supervisor.
 * @param item  The ready item.
 * @return true when it moved; false with a pending error.
 */

static bool dispatch(struct supervisor *self, sp_val *item)
{
	sp_val *entry = plan_entry(self, item);
	const char *session = spv_get_str(self->state, "session");
	const sp_val *authorized, *stored;
	struct baseline *baseline;
	sp_val *attempts, *result, *previous;
	const char *message;
	char *sha;
	double at;

	baseline = local_supervisor_capture_baseline(self->client, session);

	if (!baseline) {
		if (sp_err_is(&BridgeUnreachable)) {
			sp_err_clear();

			return record_item(self, "bridge_unreachable", item, NULL) == 0 &&
			       park(self, "bridge_unreachable") == 0;
		}

		if (sp_err_is(&SupervisorError)) {
			/*
			 * The worker is not dispatchable: running, exited or gone.
			 * The item is not dispatched into someone else's turn.
			 */

			bool exited = sp_contains(sp_err_msg(), "exited");

			sp_err_clear();

			if (record_item(self, "baseline_failed", item, NULL) < 0)
				return false;

			if (exited)
				return block_exited(self, item) == 0;

			return park(self, "worker_not_idle") == 0;
		}

		if (sp_err_is(&WatchError) || sp_err_is(&OSError) || sp_err_is(&ValueError)) {
			const char *type = take_error_type();

			return record_item(self, "baseline_failed", item,
					   spv_dict_of("error_type", spv_str(type), NULL)) == 0 &&
			       park(self, sp_fmt("baseline_failed:%s", type)) == 0;
		}

		return false;
	}

	authorized = spv_get(item, "repair_for_attempt");
	previous = list_or_empty(spv_get(item, "attempts"));

	if (authorized) {
		const sp_val *instruction = spv_get(item, "repair_instruction");

		if (!spv_is_str(instruction) || !*sp_strip(spv_as_str(instruction)) ||
		    !spv_eq(authorized, spv_int((int64_t)spv_len(previous))) ||
		    (int64_t)spv_len(previous) >= max_attempts_of(entry))
			return refuse_dispatch(self, item, "unauthorized_retry",
					       (int64_t)spv_len(previous));
	}

	attempts = spv_list();

	for (size_t i = 0; i < spv_len(previous); i++)
		spv_append(attempts, spv_copy(spv_at(previous, (int64_t)i)));

	stored = spv_get(item, "dispatched_message");

	if (spv_truthy(stored)) {
		message = spv_to_str(stored);
	} else {
		message = local_supervisor_dispatched_message(entry);

		if (!message)
			return false;
	}

	sha = message_sha256(message);

	/* A re-authorization whose instruction changed nothing is never sent again. */

	if (sent_before(attempts, sha))
		return refuse_dispatch(self, item, "duplicate_submission",
				       (int64_t)spv_len(attempts));

	spv_append(attempts, spv_dict_of("n", spv_int((int64_t)spv_len(attempts) + 1),
					 "message_sha256", spv_str(sha),
					 "dispatched_at", spv_float(now(self)), NULL));
	at = now(self);

	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_INTENT,
		       spv_dict_of("dispatched_at", spv_float(at),
				   "baseline", baseline_as_dict(baseline),
				   "attempts", attempts,
				   "attempt", spv_int((int64_t)spv_len(attempts)),
				   "dispatched_message", spv_str(message), NULL)) < 0)
		return false;

	log_event(self, spv_dict_of("event", spv_str("dispatch"), "item", spv_get(item, "id"),
				    NULL));
	result = client_call(self->client, "send",
			     spv_dict_of("session", spv_str(session), "message", spv_str(message),
					 "wait_seconds", spv_int(0), NULL));

	if (sp_err()) {
		/*
		 * The send may not have left: the intent stays, and resending after
		 * an ambiguous acknowledgement is exactly what must not happen.
		 */

		if (sp_err_is(&BridgeUnreachable)) {
			sp_err_clear();

			return record_item(self, "send_unconfirmed", item,
					   spv_dict_of("reason", spv_str("bridge_unreachable"),
						       NULL)) == 0 &&
			       park(self, LOCAL_SUPERVISOR_STOP_UNRECONCILABLE) == 0;
		}

		if (sp_err_is(&WatchError) || sp_err_is(&OSError) || sp_err_is(&ValueError)) {
			const char *type = take_error_type();

			return record_item(self, "send_failed", item,
					   spv_dict_of("error_type", spv_str(type), NULL)) == 0 &&
			       park(self, sp_fmt("send_failed:%s", type)) == 0;
		}

		return false;
	}

	/* The worker was gone before the send: blocked, the operator decides. */

	if (sp_startswith(text_or_empty(spv_get(result, "state")), "exited"))
		return block_exited(self, item) == 0;

	/* The turn counter is verified at review: the send's answer carries none. */

	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_SUBMITTED,
		       spv_dict_of("expected_turn", spv_int(baseline->messages_sent + 1),
				   NULL)) < 0)
		return false;

	return save_controller(self, LOCAL_SUPERVISOR_CTRL_RUNNING, NULL) == 0;
}

/**
 * @brief Asks the bridge for the session's state, with one bounded wait.
 *
 * @param self   The supervisor.
 * @param item   The item in flight.
 * @param state  Receives the session's state; NULL when the bridge was unreachable and the
 *               back-off was taken.
 * @return 0, or -1 with a pending error.
 */

static int wait_turn(struct supervisor *self, const sp_val *item, const char **state)
{
	sp_val *wait_seconds, *page;

	/* The smaller of the two, the poll interval winning a tie, as a float. */

	if (self->poll_seconds <= LOCAL_SUPERVISOR_MAX_POLL_SECONDS)
		wait_seconds = spv_float(self->poll_seconds);
	else
		wait_seconds = spv_int(LOCAL_SUPERVISOR_MAX_POLL_SECONDS);

	*state = NULL;
	page = client_call(self->client, "wait",
			   spv_dict_of("session", spv_get(self->state, "session"),
				       "cursor", spv_int(0), "wait_seconds", wait_seconds, NULL));

	if (sp_err()) {
		if (!sp_err_is(&BridgeUnreachable))
			return -1;

		sp_err_clear();

		if (record_item(self, "bridge_unreachable", item, NULL) < 0)
			return -1;

		return pause_for(self, self->poll_seconds * 2 < 30.0 ? self->poll_seconds * 2
				 : 30.0);
	}

	*state = text_or_empty(spv_get(page, "state"));

	return 0;
}

/**
 * @brief After an acknowledged send, takes a first look at the session.
 *
 * The send waited no seconds, so the turn may already be over: "submitted"
 * then goes straight to "review". A session still running becomes
 * "running", to be polled by await_turn().
 *
 * @param self  The supervisor.
 * @param item  The submitted item.
 * @return true when it moved; false when it did not, or with a pending error.
 */

static bool confirm_submitted(struct supervisor *self, sp_val *item)
{
	const char *state;

	if (wait_turn(self, item, &state) < 0 || !state)
		return false;

	if (sp_startswith(state, "exited"))
		return block_exited(self, item) == 0;

	if (sp_streq(state, "idle"))
		return transition(self, item, LOCAL_SUPERVISOR_ITEM_REVIEW,
				  spv_dict_of("finished_at", spv_float(now(self)), NULL)) == 0;

	return transition(self, item, LOCAL_SUPERVISOR_ITEM_RUNNING, NULL) == 0;
}

/**
 * @brief Polls a running turn until the session is idle again.
 *
 * @param self  The supervisor.
 * @param item  The running item.
 * @return true when it moved; false when it did not, or with a pending error.
 */

static bool await_turn(struct supervisor *self, sp_val *item)
{
	const char *state;

	if (wait_turn(self, item, &state) < 0 || !state)
		return false;

	if (sp_startswith(state, "exited"))
		return block_exited(self, item) == 0;

	if (sp_streq(state, "idle"))
		return transition(self, item, LOCAL_SUPERVISOR_ITEM_REVIEW,
				  spv_dict_of("finished_at", spv_float(now(self)), NULL)) == 0;

	return false;
}

/**
 * @brief Tells whether the operator opted this item in and configured a repair.
 *
 * Both, never one: without the callback the attempt bound is inert, and
 * without the opt-in the callback is never consulted.
 *
 * @param self  The supervisor.
 * @param item  The state item.
 * @return true when a bounded recovery may be requested.
 */

static bool recovery_enabled(const struct supervisor *self, const sp_val *item)
{
	if (!self->repair)
		return false;

	return max_attempts_of(plan_entry(self, item)) > 1;
}

/**
 * @brief Collects the evidence of the dispatch that actually went out.
 *
 * A retry's audit records the corrected text: the correlation is against
 * the exact submission stored at the dispatch. Only a recovery-enabled item
 * may collect a known abnormal ending, and only to request a repair.
 *
 * @param self   The supervisor.
 * @param item   The state item.
 * @param entry  Its plan entry.
 * @return The evidence; NULL with a pending error.
 * @exception IncompleteEvidence as local_supervisor_collect_evidence().
 */

static struct local_supervisor_evidence *collect(struct supervisor *self, const sp_val *item,
						 const sp_val *entry)
{
	struct local_supervisor_collect_evidence_opts opts =
		LOCAL_SUPERVISOR_COLLECT_EVIDENCE_OPTS_DEFAULTS;
	const sp_val *stored = spv_get(item, "dispatched_message");
	struct baseline *baseline;
	const char *message;

	if (!spv_has(item, "baseline"))
		return static_cast<struct local_supervisor_evidence*>(sp_raise(&KeyError, "'baseline'"));

	if (spv_truthy(stored)) {
		message = spv_to_str(stored);
	} else {
		if (!spv_has(entry, "message"))
			return static_cast<struct local_supervisor_evidence*>(sp_raise(&KeyError, "'message'"));

		message = spv_to_str(spv_get(entry, "message"));
	}

	baseline = baseline_from_dict(spv_get(item, "baseline"));

	if (!baseline)
		return NULL;

	opts.allow_attributed_abnormal = recovery_enabled(self, item);

	return local_supervisor_collect_evidence(self->client, spv_get_str(self->state, "session"),
						 baseline, message, &opts);
}

/**
 * @brief Records the failed attempt in the item's history, before anything else.
 *
 * Its cause and evidence identifiers go into the attempt history (the state
 * only), never overwritten by a later attempt. The state is not saved here.
 *
 * @param self      The supervisor.
 * @param item      The state item.
 * @param evidence  The attempt's evidence, or NULL.
 * @param cause     The explicit failure cause.
 */

static void record_failure(struct supervisor *self, sp_val *item,
			   const struct local_supervisor_evidence *evidence, const char *cause)
{
	const sp_val *previous = list_or_empty(spv_get(item, "attempts"));
	const sp_val *stored = spv_get(item, "attempt");
	sp_val *attempts = spv_list(), *entry;
	bool merged = false;
	int64_t n;

	if (spv_truthy(stored))
		n = spv_as_int(stored, 1);
	else
		n = spv_len(previous) ? (int64_t)spv_len(previous) : 1;

	entry = spv_dict_of("n", spv_int(n), "cause", spv_str(cause),
			    "ended_at", spv_float(now(self)),
			    "evidence", evidence ? local_supervisor_evidence_as_dict(evidence)
			    : NULL, NULL);

	for (size_t i = 0; i < spv_len(previous); i++) {
		sp_val *existing = spv_copy(spv_at(previous, (int64_t)i));

		if (!merged && spv_eq(spv_get(existing, "n"), spv_get(entry, "n"))) {
			spv_update(existing, entry);
			merged = true;
		}

		spv_append(attempts, existing);
	}

	if (!merged)
		spv_append(attempts, entry);

	spv_set(item, "attempts", attempts);
	spv_set(item, "evidence", evidence ? local_supervisor_evidence_as_dict(evidence) : NULL);
	spv_set_str(item, "failure", cause);
}

/**
 * @brief Stops a bounded recovery cleanly: the item fails, evidence kept, the run parks.
 *
 * @param self         The supervisor.
 * @param item         The state item.
 * @param evidence     The failed attempt's evidence.
 * @param used         The attempt that failed.
 * @param result       The recovery result.
 * @param park_reason  The stop reason of the run.
 * @param error_type   Type of the architect's error, or NULL.
 * @return true, or false with a pending error.
 */

static bool stop_recovery(struct supervisor *self, sp_val *item,
			  const struct local_supervisor_evidence *evidence, int64_t used,
			  const char *result, const char *park_reason, const char *error_type)
{
	sp_val *verdict = spv_dict_of("kind", spv_str("recovery"), "result", spv_str(result),
				      "attempt", spv_int(used), NULL);

	if (error_type)
		spv_set_str(verdict, "error_type", error_type);

	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_FAILED,
		       spv_dict_of("verdict", verdict,
				   "evidence", local_supervisor_evidence_as_dict(evidence),
				   NULL)) < 0)
		return false;

	if (record(self, spv_dict_of("event", spv_str("recovery_stopped"),
				     "item", spv_get(item, "id"), "result", spv_str(result),
				     "attempt", spv_int(used), "at", spv_float(now(self)),
				     NULL)) < 0)
		return false;

	return park(self, park_reason) == 0;
}

/**
 * @brief Makes one bounded, durable recovery decision.
 *
 * Reached only for a known attributable failure of an opted-in item with a
 * configured repair. The corrective instruction lives in the state only,
 * never in the journal, and every retry field is written in the one atomic
 * save of the "ready" transition.
 *
 * @param self      The supervisor.
 * @param item      The state item.
 * @param entry     Its plan entry.
 * @param evidence  The failed attempt's evidence.
 * @param cause     The failure cause.
 * @return true, or false with a pending error.
 */

static bool repair_attempt(struct supervisor *self, sp_val *item, const sp_val *entry,
			   const struct local_supervisor_evidence *evidence, const char *cause)
{
	int64_t max_attempts = max_attempts_of(entry);
	int64_t used = attempt_of(item);
	const char *reason = evidence->turn_reason;
	const char *instruction, *prefix, *message;

	record_failure(self, item, evidence, cause);

	/* Unreachable in practice: such a raise never returns evidence. */

	if (!reason || (!sp_set_has(local_supervisor_recoverable_reasons(), reason) &&
			!sp_streq(reason, LOCAL_SUPERVISOR_REASON_COMPLETED)))
		return stop_recovery(self, item, evidence, used,
				     LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE,
				     LOCAL_SUPERVISOR_REASON_ITEM_FAILED, NULL);

	if (used >= max_attempts)
		return stop_recovery(self, item, evidence, used,
				     LOCAL_SUPERVISOR_STOP_REPAIR_EXHAUSTED,
				     LOCAL_SUPERVISOR_REASON_ITEM_FAILED, NULL);

	instruction = self->repair(self->repair_ctx, self->plan, entry,
				   local_supervisor_evidence_for_review(evidence), used + 1);

	if (sp_err()) {
		/* A failed repair is neither a pass nor a retry: the operator decides. */

		if (!sp_err_is(&Exception))
			return false;

		return stop_recovery(self, item, evidence, used,
				     LOCAL_SUPERVISOR_STOP_REPAIR_UNAVAILABLE,
				     LOCAL_SUPERVISOR_STOP_REPAIR_UNAVAILABLE, take_error_type());
	}

	if (!instruction || !*sp_strip(instruction) ||
	    sp_cplen(instruction) > LOCAL_SUPERVISOR_MAX_REPAIR_CHARS)
		return stop_recovery(self, item, evidence, used,
				     LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE,
				     LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE, NULL);

	prefix = local_supervisor_dispatched_message(entry);

	if (!prefix)
		return false;

	message = sp_fmt("%s\n\n%s\n%s", prefix, LOCAL_SUPERVISOR_REPAIR_MARK, instruction);

	/* An identical correction of an identical submission is a duplicate, not a repair. */

	if (sent_before(list_or_empty(spv_get(item, "attempts")), message_sha256(message)))
		return stop_recovery(self, item, evidence, used,
				     LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE,
				     LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE, NULL);

	/*
	 * The ready state only ever appears with its full authorization on
	 * disk: a crash in between cannot dispatch the old message, and a
	 * restart resumes the attempt without calling the repair again.
	 */

	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_READY, spv_dict_of(
			       "verdict", spv_dict_of(
				       "kind", spv_str("recovery"),
				       "result", spv_str("retry_authorized"),
				       "attempt", spv_int(used),
				       "instruction_sha256", spv_str(message_sha256(instruction)),
				       "evidence", local_supervisor_evidence_as_dict(evidence), NULL),
			       "evidence", local_supervisor_evidence_as_dict(evidence),
			       "repair_instruction", spv_str(instruction),
			       "repair_for_attempt", spv_int(used),
			       "dispatched_message", spv_str(message), NULL)) < 0)
		return false;

	return record(self, spv_dict_of("event", spv_str("repair_authorized"),
					"item", spv_get(item, "id"), "attempt", spv_int(used),
					"next_attempt", spv_int(used + 1),
					"at", spv_float(now(self)), NULL)) == 0;
}

/**
 * @brief Parks the run waiting for the operator, a verdict recorded on the item.
 *
 * @param self     The supervisor.
 * @param item     The state item, left in "review".
 * @param verdict  The item's verdict dict.
 * @return true, or false with a pending error.
 */

static bool await_operator(struct supervisor *self, sp_val *item, sp_val *verdict)
{
	spv_set(item, "verdict", verdict);

	if (journal_save(self->journal, self->state) < 0)
		return false;

	if (record_item(self, "awaiting_operator", item, NULL) < 0)
		return false;

	return save_controller(self, LOCAL_SUPERVISOR_CTRL_WAITING, NULL) == 0;
}

/**
 * @brief Blocks an item and the controller for a reason of the evidence.
 *
 * @param self    The supervisor.
 * @param item    The state item.
 * @param reason  The item's reason and the run's stop reason.
 * @return true, or false with a pending error.
 */

static bool block_item(struct supervisor *self, sp_val *item, const char *reason)
{
	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_BLOCKED,
		       spv_dict_of("reason", spv_str(reason), NULL)) < 0)
		return false;

	return save_controller(self, LOCAL_SUPERVISOR_CTRL_BLOCKED, reason) == 0;
}

/**
 * @brief Fails an item with a verdict and its evidence, then parks the run.
 *
 * @param self      The supervisor.
 * @param item      The state item.
 * @param verdict   The verdict recorded.
 * @param evidence  The turn's evidence.
 * @return true, or false with a pending error.
 */

static bool fail_item(struct supervisor *self, sp_val *item, sp_val *verdict,
		      const struct local_supervisor_evidence *evidence)
{
	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_FAILED,
		       spv_dict_of("verdict", verdict,
				   "evidence", local_supervisor_evidence_as_dict(evidence),
				   NULL)) < 0)
		return false;

	return park(self, LOCAL_SUPERVISOR_REASON_ITEM_FAILED) == 0;
}

/**
 * @brief Passes an item with a verdict and its evidence.
 *
 * @param self      The supervisor.
 * @param item      The state item.
 * @param verdict   The verdict recorded.
 * @param evidence  The turn's evidence.
 * @return true, or false with a pending error.
 */

static bool pass_item(struct supervisor *self, sp_val *item, sp_val *verdict,
		      const struct local_supervisor_evidence *evidence)
{
	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_PASSED,
		       spv_dict_of("verdict", verdict,
				   "evidence", local_supervisor_evidence_as_dict(evidence),
				   NULL)) < 0)
		return false;

	log_event(self, spv_dict_of("event", spv_str("item_passed"), "item", spv_get(item, "id"),
				    NULL));

	return true;
}

/**
 * @brief Judges the finished turn: by the predicate, the evaluator, or the operator.
 *
 * The evidence is collected first, attributed to exactly this turn; anything
 * that cannot be attributed blocks. A turn that did not end completed never
 * passes. A required terminal test is checked before any verdict is
 * honoured. A "manual" predicate, an ambiguous verdict and a failed
 * evaluator all park the run waiting for the operator's --review.
 *
 * @param self  The supervisor.
 * @param item  The item under review.
 * @return true when it moved; false with a pending error.
 */

static bool review_item(struct supervisor *self, sp_val *item)
{
	sp_val *entry = plan_entry(self, item);
	const sp_val *accepts = spv_get(entry, "accepts");
	const sp_val *predicate = spv_truthy(accepts) ? accepts : spv_dict();
	struct local_supervisor_evidence *evidence;
	const sp_val *decision_value, *requires_;
	sp_val *verdict, *judged;
	const char *reason;

	if (!spv_truthy(spv_get(item, "baseline"))) {
		if (transition(self, item, LOCAL_SUPERVISOR_ITEM_BLOCKED,
			       spv_dict_of("reason", spv_str(LOCAL_SUPERVISOR_REASON_TURN_UNVERIFIED),
					   NULL)) < 0)
			return false;

		return park(self, LOCAL_SUPERVISOR_REASON_TURN_UNVERIFIED) == 0;
	}

	evidence = collect(self, item, entry);

	if (!evidence) {
		/*
		 * Uncertain dispatch is never retried, for a recovery-enabled item
		 * too, and the repair callback is never invoked for it.
		 */

		if (sp_err_is(&IncompleteEvidence)) {
			const char *why = sp_strdup(sp_err_msg());

			sp_err_clear();

			if (record_item(self, "evidence_incomplete", item,
					spv_dict_of("reason", spv_str(why), NULL)) < 0)
				return false;

			return block_item(self, item, LOCAL_SUPERVISOR_REASON_EVIDENCE_UNATTRIBUTABLE);
		}

		if (sp_err_is(&WatchError) || sp_err_is(&OSError) || sp_err_is(&ValueError)) {
			const char *type = take_error_type();

			if (record_item(self, "evidence_unreadable", item,
					spv_dict_of("error_type", spv_str(type), NULL)) < 0)
				return false;

			return block_item(self, item, LOCAL_SUPERVISOR_REASON_EVIDENCE_UNREADABLE);
		}

		return false;
	}

	reason = evidence->turn_reason;

	/*
	 * Before any evaluator, predicate or manual path: a turn that did not
	 * end completed never passes. A known attributable abnormal ending of an
	 * opted-in item may request one repair; any other fails here.
	 */

	if (!reason || !sp_streq(reason, LOCAL_SUPERVISOR_REASON_COMPLETED)) {
		const char *cause = reason && *reason ? sp_fmt("turn_%s", reason)
				    : "turn_reason_absent";

		if (reason && sp_set_has(local_supervisor_recoverable_reasons(), reason) &&
		    recovery_enabled(self, item))
			return repair_attempt(self, item, entry, evidence, cause);

		if (record_item(self, "item_failed", item,
				spv_dict_of("reason", spv_str(reason && *reason ? reason
								: "reason_absent"), NULL)) < 0)
			return false;

		record_failure(self, item, evidence, cause);

		return fail_item(self, item, spv_dict_of(
					 "kind", spv_str("recovery"),
					 "result", spv_str(LOCAL_SUPERVISOR_STOP_REPAIR_UNUSABLE),
					 "turn_reason", spv_str(reason),
					 "attempt", spv_int(attempt_of(item)), NULL), evidence);
	}

	verdict = reviewer_verdict(self->reviewer, self->plan, entry,
				   local_supervisor_evidence_for_review(evidence));

	if (sp_err())
		return false;

	decision_value = spv_get(verdict, "verdict");

	/*
	 * A required terminal test that the recorded calls do not show as run
	 * and exited 0 fails the item whatever the reviewer said.
	 */

	requires_ = local_supervisor_required_test_plan_entry(entry);

	if (requires_) {
		const char *required = local_supervisor_recorded_exit_evidence(evidence->tool_calls,
									       requires_);

		if (!sp_streq(required, "pass")) {
			const char *cause = sp_fmt("required_test_%s", required);

			if (record_item(self, "required_test_failed", item, NULL) < 0)
				return false;

			if (recovery_enabled(self, item))
				return repair_attempt(self, item, entry, evidence, cause);

			record_failure(self, item, evidence, cause);

			return fail_item(self, item, spv_dict_of("kind", spv_str("required_test"),
								 "result", spv_str(required),
								 NULL), evidence);
		}
	}

	if (is_text(decision_value, "pass"))
		return pass_item(self, item, verdict, evidence);

	if (is_text(decision_value, "fail")) {
		if (record_item(self, "item_failed", item, NULL) < 0)
			return false;

		/* A failed item is retried only on the operator's opt-in with a repair. */

		if (recovery_enabled(self, item))
			return repair_attempt(self, item, entry, evidence, "reviewer_fail");

		record_failure(self, item, evidence, "reviewer_fail");

		return fail_item(self, item, verdict, evidence);
	}

	if (is_text(decision_value, "ambiguous")) {
		/*
		 * An uncertain verdict is not a pass. With a complete, attributed
		 * turn and an enabled repair policy, the architect may resolve it;
		 * otherwise the operator decides, the verdict retained.
		 */

		if (recovery_enabled(self, item) && evidence->complete && !evidence->truncated &&
		    !is_text(spv_get(predicate, "kind"), "manual") &&
		    attempt_of(item) < max_attempts_of(entry)) {
			if (record_item(self, "reviewer_ambiguous", item, NULL) < 0)
				return false;

			return repair_attempt(self, item, entry, evidence, "reviewer_ambiguous");
		}

		return await_operator(self, item, spv_dict_of(
					      "kind", spv_str("reviewer"),
					      "state", spv_str("awaiting_operator"),
					      "verdict", verdict, NULL));
	}

	/* No evaluator answered: the plan's predicate decides, "manual" the operator. */

	if (is_text(spv_get(predicate, "kind"), "manual"))
		return await_operator(self, item, spv_dict_of(
					      "kind", spv_str("manual"),
					      "state", spv_str("awaiting_operator"), NULL));

	judged = local_supervisor_judge(predicate, spv_dict_of(
						"console", spv_str(evidence->console),
						"tool_calls", evidence->tool_calls,
						"complete", spv_bool(evidence->complete),
						"audit_found", spv_bool(evidence->audit_session != NULL),
						NULL));

	if (sp_err()) {
		const char *why;

		if (!sp_err_is(&IncompleteEvidence))
			return false;

		why = sp_strdup(sp_err_msg());
		sp_err_clear();

		if (record_item(self, "evidence_incomplete", item,
				spv_dict_of("reason", spv_str(why), NULL)) < 0)
			return false;

		return block_item(self, item, LOCAL_SUPERVISOR_REASON_EVIDENCE_INCOMPLETE);
	}

	if (spv_is_bool(judged) && spv_truthy(judged))
		return pass_item(self, item, spv_bool(true), evidence);

	if (transition(self, item, LOCAL_SUPERVISOR_ITEM_FAILED,
		       spv_dict_of("verdict", spv_bool(false),
				   "evidence", local_supervisor_evidence_as_dict(evidence),
				   NULL)) < 0)
		return false;

	if (record_item(self, "item_failed", item, NULL) < 0)
		return false;

	return park(self, LOCAL_SUPERVISOR_REASON_ITEM_FAILED) == 0;
}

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

bool supervisor_step(struct supervisor *self)
{
	const sp_val *controller = spv_get(self->state, "controller");
	const sp_val *state;
	sp_val *item;

	if (is_text(controller, LOCAL_SUPERVISOR_CTRL_STOPPED) ||
	    is_text(controller, LOCAL_SUPERVISOR_CTRL_BLOCKED) ||
	    is_text(controller, LOCAL_SUPERVISOR_CTRL_DONE) ||
	    is_text(controller, LOCAL_SUPERVISOR_CTRL_WAITING))
		return false;

	/* The item in flight first: a ready item behind it waits. */

	item = open_item(self);

	if (!item)
		item = next_ready(self);

	if (!item) {
		if (save_controller(self, LOCAL_SUPERVISOR_CTRL_DONE, NULL) < 0)
			return false;

		return record(self, spv_dict_of("event", spv_str("plan_complete"),
						"at", spv_float(now(self)), NULL)) == 0;
	}

	state = spv_get(item, "state");

	if (is_text(state, LOCAL_SUPERVISOR_ITEM_READY))
		return dispatch(self, item);

	if (is_text(state, LOCAL_SUPERVISOR_ITEM_INTENT)) {
		/*
		 * A previous run died between the durable intent and the send's
		 * acknowledgement: the send may or may not have happened, and it
		 * is neither resent nor guessed at.
		 */

		if (save_controller(self, LOCAL_SUPERVISOR_CTRL_BLOCKED,
				    LOCAL_SUPERVISOR_STOP_UNRECONCILABLE) < 0)
			return false;

		return record(self, spv_dict_of("event", spv_str("blocked"),
						"item", spv_get(item, "id"),
						"reason", spv_str(LOCAL_SUPERVISOR_STOP_UNRECONCILABLE),
						"at", spv_float(now(self)), NULL)) == 0;
	}

	if (is_text(state, LOCAL_SUPERVISOR_ITEM_SUBMITTED))
		return confirm_submitted(self, item);

	if (is_text(state, LOCAL_SUPERVISOR_ITEM_RUNNING))
		return await_turn(self, item);

	if (is_text(state, LOCAL_SUPERVISOR_ITEM_REVIEW))
		return review_item(self, item);

	return false;
}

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

const char *supervisor_run(struct supervisor *self, const struct supervisor_run_opts *opts)
{
	int64_t steps = 0;

	while (true) {
		const char *controller;
		bool moved;

		if (opts && opts->stop_when && opts->stop_when(opts->stop_when_ctx)) {
			if (supervisor_stop(self, LOCAL_SUPERVISOR_STOP_OPERATOR) < 0)
				return NULL;

			return spv_get_str(self->state, "controller");
		}

		controller = spv_get_str(self->state, "controller");

		if (controller && sp_strv_contains(local_supervisor_run_ends(), controller))
			return controller;

		moved = supervisor_step(self);

		if (sp_err())
			return NULL;

		steps++;

		if (!moved && pause_for(self, self->poll_seconds) < 0)
			return NULL;

		if (opts && opts->max_steps && steps >= spv_as_int(opts->max_steps, 0))
			return spv_get_str(self->state, "controller");
	}
}

/**
 * @brief Records an explicit stop, durably.
 *
 * @param self    The supervisor.
 * @param reason  The stop reason; NULL for LOCAL_SUPERVISOR_STOP_OPERATOR.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the state cannot be written.
 */

int supervisor_stop(struct supervisor *self, const char *reason)
{
	reason = sp_or(reason, LOCAL_SUPERVISOR_STOP_OPERATOR);

	if (save_controller(self, LOCAL_SUPERVISOR_CTRL_STOPPED, reason) < 0)
		return -1;

	return record(self, spv_dict_of("event", spv_str("stopped"), "reason", spv_str(reason),
					"at", spv_float(now(self)), NULL));
}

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

const char *supervisor_review(struct supervisor *self, bool accept)
{
	sp_val *items = state_items(self);
	sp_val *item = NULL;

	for (size_t i = 0; i < spv_len(items) && !item; i++) {
		sp_val *candidate = spv_at(items, (int64_t)i);
		const sp_val *verdict = spv_get(candidate, "verdict");

		if (spv_is_dict(verdict) && is_text(spv_get(verdict, "state"), "awaiting_operator") &&
		    is_text(spv_get(candidate, "state"), LOCAL_SUPERVISOR_ITEM_REVIEW))
			item = candidate;
	}

	if (!item)
		return static_cast<const char*>(sp_raise(&SupervisorError, "no item awaits the operator's review"));

	if (transition(self, item, accept ? LOCAL_SUPERVISOR_ITEM_PASSED : LOCAL_SUPERVISOR_ITEM_FAILED,
		       spv_dict_of("verdict", spv_dict_of(
					   "kind", spv_str("manual"),
					   "state", spv_str(accept ? "accepted" : "refused"),
					   "by", spv_str("operator"), NULL), NULL)) < 0)
		return NULL;

	log_event(self, spv_dict_of("event", spv_str("operator_review"), "item", spv_get(item, "id"),
				    "accept", spv_bool(accept), NULL));

	/* The run resumes: the next ready item follows, or the plan is done. */

	if (save_controller(self, LOCAL_SUPERVISOR_CTRL_RUNNING, NULL) < 0)
		return NULL;

	return spv_get_str(item, "id");
}

/**
 * @brief Makes the tools/call exchange for "send" and "wait", as spear-supervisor.
 *
 * Every other tool goes to the watch client's own exchange.
 *
 * @param ctx        The struct bridge_client.
 * @param name       The tool.
 * @param arguments  Its arguments dict.
 * @return The tool's decoded answer; NULL with a pending error.
 */

static sp_val *bridge_client_dispatch(void *ctx, const char *name, const sp_val *arguments)
{
	return bridge_client_call(static_cast<struct bridge_client*>(ctx), name, arguments);
}

/**
 * @brief Builds a client of the bridge at url.
 *
 * @param url    The bridge's MCP endpoint.
 * @param token  The bridge token.
 * @return The client; its client member is what supervisor_new() takes.
 */

struct bridge_client *bridge_client_new(const char *url, const char *token)
{
	struct bridge_client *self = SP_NEW(struct bridge_client);

	self->client = client_new(url, token);
	self->client->call = bridge_client_dispatch;
	self->client->call_ctx = self;

	return self;
}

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
			   const sp_val *arguments)
{
	struct sp_http_req *req;
	struct sp_http_resp *resp;
	sp_val *payload, *reply, *result, *content;
	struct sp_buf *text = sp_buf_new();
	char *body;

	if (!sp_streq(name, "send") && !sp_streq(name, "wait"))
		return client_call_base(self->client, name, arguments);

	payload = spv_dict_of(
		"jsonrpc", spv_str("2.0"), "id", spv_int(1), "method", spv_str("tools/call"),
		"params", spv_dict_of(
			"name", spv_str(name), "arguments", spv_copy(arguments),
			"_meta", spv_dict_of(
				"io.modelcontextprotocol/protocolVersion",
				spv_str(LOCAL_SUPERVISOR_PROTOCOL),
				"io.modelcontextprotocol/clientInfo",
				spv_dict_of("name", spv_str("spear-supervisor"),
					    "version", spv_str("1"), NULL),
				"io.modelcontextprotocol/clientCapabilities", spv_dict(), NULL),
			NULL), NULL);
	body = sp_json_dumps(payload);

	if (!body)
		return NULL;

	req = sp_http_req_new("POST", self->client->url);
	sp_http_req_header(req, "Authorization", sp_cat("Bearer ", self->client->token, NULL));
	sp_http_req_header(req, "Content-Type", "application/json");
	sp_http_req_header(req, "Accept", "application/json, text/event-stream");
	sp_http_req_header(req, "MCP-Protocol-Version", LOCAL_SUPERVISOR_PROTOCOL);
	sp_http_req_header(req, "Mcp-Method", "tools/call");
	sp_http_req_header(req, "Mcp-Name", name);
	req->body = body;
	req->body_len = strlen(body);
	req->timeout = 30;
	req->follow_redirects = true;
	req->max_redirects = 10;
	resp = sp_http_request(req);

	/* The error says what failed and never what was sent: the request carries the token. */

	if (!resp) {
		const char *why;

		if (!sp_err_is(&OSError))
			return NULL;

		why = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&BridgeUnreachable, "no bridge at %s (%s): spear-connect status",
				self->client->url, why));
	}

	if (resp->status < 200 || resp->status >= 300)
		return static_cast<sp_val*>(sp_raise(resp->status >= 500 ? &BridgeUnreachable : &WatchError,
				"the bridge answered HTTP %d%s", resp->status,
				resp->status == 401 || resp->status == 403 ? " (wrong token?)" : ""));

	reply = sp_json_loads(resp->body);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&WatchError, "the bridge's answer is not JSON"));
	}

	if (spv_is_dict(reply) && spv_has(reply, "error"))
		return static_cast<sp_val*>(sp_raise(&WatchError, "bridge error: %s",
				spv_to_str(spv_get(spv_get(reply, "error"), "message"))));

	result = spv_get(reply, "result");
	content = list_or_empty(spv_get(result, "content"));

	for (size_t i = 0; i < spv_len(content); i++)
		sp_buf_add(text, spv_str_or(spv_get(spv_at(content, (int64_t)i), "text"), ""));

	if (spv_truthy(spv_get(result, "isError")))
		return static_cast<sp_val*>(sp_raise(&WatchError, "%s", sp_buf_str(text)));

	return sp_json_loads(sp_buf_str(text));
}

/**
 * @brief Renders a status for the terminal.
 *
 * @param status  A dict as supervisor_status() returns it.
 * @return One line each for the controller, the plan and the session, then one per item; NULL
 *         with a pending error.
 * @exception KeyError when the status lacks a field.
 */

char *local_supervisor_render_status(const sp_val *status)
{
	static const char *const required[] = { "controller", "plan_fingerprint", "session",
						"items" };
	struct sp_strv *lines = sp_strv_new();
	const sp_val *items, *stop_reason;

	for (size_t i = 0; i < SP_ARRAY_LEN(required); i++)
		if (!spv_has(status, required[i]))
			return static_cast<char*>(sp_raise(&KeyError, "%s", sp_repr(required[i])));

	stop_reason = spv_get(status, "stop_reason");
	sp_strv_push(lines, sp_fmt("controller  %s%s", spv_to_str(spv_get(status, "controller")),
				   spv_truthy(stop_reason) ?
				   sp_fmt(" (%s)", spv_to_str(stop_reason)) : ""));
	sp_strv_push(lines, sp_fmt("plan        %s",
				   spv_to_str(spv_get(status, "plan_fingerprint"))));
	sp_strv_push(lines, sp_fmt("session     %s", spv_to_str(spv_get(status, "session"))));
	items = list_or_empty(spv_get(status, "items"));

	for (size_t i = 0; i < spv_len(items); i++) {
		const sp_val *item = spv_at(items, (int64_t)i);
		const sp_val *turn = spv_get(item, "turn");
		const sp_val *expected = spv_get(item, "expected_turn");

		if (!spv_has(item, "id") || !spv_has(item, "state"))
			return static_cast<char*>(sp_raise(&KeyError, "%s", spv_has(item, "id") ? "'state'" : "'id'"));

		sp_strv_push(lines, sp_fmt("  %s  %s%s%s", spv_to_str(spv_get(item, "id")),
					   spv_to_str(spv_get(item, "state")),
					   spv_truthy(turn) ?
					   sp_fmt("  turn %s", spv_to_str(turn)) : "",
					   spv_truthy(expected) ?
					   sp_fmt("  expected turn %s", spv_to_str(expected)) : ""));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Remembers that a SIGTERM asked the run to end.
 *
 * @param ctx  The flag to set.
 * @param sig  The signal.
 */

static void request_stop(void *ctx, int sig)
{
	__atomic_store_n((int *)ctx, 1, __ATOMIC_SEQ_CST);
}

/**
 * @brief Tells the run whether a SIGTERM asked it to end.
 *
 * @param ctx  The flag request_stop() sets.
 * @return true once a stop was asked.
 */

static bool stop_requested(void *ctx)
{
	return __atomic_load_n((int *)ctx, __ATOMIC_SEQ_CST) != 0;
}

/**
 * @brief Prints the persisted state for --status.
 *
 * @param journal  The state directory.
 * @return The exit code; -1 with a pending error.
 */

static int print_persisted(struct journal *journal)
{
	sp_val *persisted = journal_load(journal), *items, *listed;
	char *text;

	if (sp_err())
		return -1;

	if (!persisted) {
		sp_eprint("spear-supervisor: no state yet; run --step or --run");

		return 1;
	}

	items = spv_list();
	listed = list_or_empty(spv_get(persisted, "items"));

	for (size_t i = 0; i < spv_len(listed); i++) {
		const sp_val *item = spv_at(listed, (int64_t)i);

		spv_append(items, spv_dict_of("id", spv_get(item, "id"),
					      "state", spv_get(item, "state"),
					      "turn", spv_get(item, "turn"),
					      "expected_turn", spv_get(item, "expected_turn"),
					      NULL));
	}

	text = local_supervisor_render_status(spv_dict_of(
		"controller", spv_get(persisted, "controller"),
		"plan_fingerprint",
		spv_str(sp_cpslice(spv_str_or(spv_get(persisted, "plan_fingerprint"), ""), 0, 16)),
		"session", spv_get(persisted, "session"),
		"stop_reason", spv_get(persisted, "stop_reason"),
		"items", items, NULL));

	if (!text)
		return -1;

	sp_print("%s", text);

	return 0;
}

/**
 * @brief Prints the step journal for --journal, one JSON line per step.
 *
 * @param journal  The state directory.
 * @return 0; -1 with a pending error.
 */

static int print_journal(struct journal *journal)
{
	sp_val *events = journal_read_journal(journal, LOCAL_SUPERVISOR_STORE_JOURNAL_LIMIT);

	if (!events)
		return -1;

	for (size_t i = 0; i < spv_len(events); i++) {
		char *line = sp_json_dumps_ex(spv_at(events, (int64_t)i),
					      SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

		if (!line)
			return -1;

		sp_print("%s", line);
	}

	return 0;
}

/**
 * @brief Wires the reviewer and the repair architect the operator selected.
 *
 * The OpenAI key is read here from the operator's environment and passed to
 * the one callable that uses it: never to the plan, the journal or the worker.
 *
 * @param args      The parsed command line.
 * @param reviewer  Receives the reviewer, or NULL for the plan's predicate.
 * @param opts      Receives the repair callback.
 * @return 0, or -1 with a pending error.
 * @exception ReviewConfigError when the selected configuration is not runnable.
 */

static int wire_judges(const sp_val *args, struct reviewer **reviewer,
		       struct supervisor_new_opts *opts)
{
	const char *choice = sp_args_get_str(args, "reviewer");
	const char *repair = sp_args_get_str(args, "repair");
	const char *api_base = sp_args_get_str(args, "api_base");
	const char *model = sp_args_get_str(args, "model");
	const char *key = sp_env_get("SPEAR_SUPERVISOR_OPENAI_API_KEY", "");
	local_supervisor_review_evaluate_fn evaluate;
	void *ctx;

	*reviewer = NULL;

	if (sp_streq(choice, "local")) {
		struct local_supervisor_review_model_reviewer_opts local =
			LOCAL_SUPERVISOR_REVIEW_MODEL_REVIEWER_OPTS_DEFAULTS;

		local.api_base = api_base;
		local.model = model;

		if (local_supervisor_review_model_reviewer(&local, &evaluate, &ctx) < 0)
			return -1;

		*reviewer = reviewer_new(evaluate, ctx);
	}

	if (sp_streq(choice, "openai")) {
		struct local_supervisor_review_openai_reviewer_opts remote = {
			.model = model, .api_key = key,
		};

		if (local_supervisor_review_openai_reviewer(&remote, &evaluate, &ctx) < 0)
			return -1;

		*reviewer = reviewer_new(evaluate, ctx);
	}

	if (sp_streq(repair, "local")) {
		struct local_supervisor_review_local_repairer_opts local =
			LOCAL_SUPERVISOR_REVIEW_LOCAL_REPAIRER_OPTS_DEFAULTS;

		local.api_base = api_base;
		local.model = model;

		if (local_supervisor_review_local_repairer(&local, &opts->repair,
							   &opts->repair_ctx) < 0)
			return -1;
	}

	if (sp_streq(repair, "openai")) {
		struct local_supervisor_review_openai_repairer_opts remote = {
			.model = model, .api_key = key,
		};

		if (local_supervisor_review_openai_repairer(&remote, &opts->repair,
							    &opts->repair_ctx) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Runs the action the command line asks for, the locks already held.
 *
 * @param parser   The parser, for the usage error.
 * @param args     The parsed command line.
 * @param journal  The state directory.
 * @param plan     The validated plan.
 * @param lease    Receives the worker lease once it is taken.
 * @param stop     The SIGTERM flag.
 * @return The exit code; -1 with a pending error.
 */

static int run_action(struct sp_args *parser, const sp_val *args, struct journal *journal,
		      sp_val *plan, struct worker_lease **lease, int *stop)
{
	struct supervisor_new_opts opts = SUPERVISOR_NEW_OPTS_DEFAULTS;
	const char *url = sp_args_get_str(args, "url");
	struct bridge_client *client;
	struct supervisor *supervisor;
	const char *review, *controller;
	char *token, *text;

	if (sp_args_get_bool(args, "status"))
		return print_persisted(journal);

	if (sp_args_get_bool(args, "journal"))
		return print_journal(journal);

	/*
	 * The per-worker lease: no second controller of this machine dispatches
	 * to the same (bridge URL, session). Inspection above is not dispatch
	 * and does not take it.
	 */

	*lease = worker_lease_new(local_supervisor_lease_root(), url,
				  spv_get_str(plan, "session"));

	if (worker_lease_acquire(*lease) < 0) {
		if (!sp_err_is(&SupervisorLockError))
			return -1;

		sp_eprint("spear-supervisor: %s", sp_err_msg());
		sp_err_clear();

		return 3;
	}

	token = bridge_watch_load_token(sp_args_get_str(args, "state_dir"));

	if (!token)
		return -1;

	client = bridge_client_new(url, token);

	if (wire_judges(args, &opts.reviewer, &opts) < 0)
		return -1;

	opts.poll_seconds = sp_args_get_float(args, "interval", 5.0);
	supervisor = supervisor_new(client->client, journal, plan, &opts);

	if (!supervisor)
		return -1;

	review = sp_args_get_str(args, "review");

	if (review) {
		const char *id = supervisor_review(supervisor, sp_streq(review, "accept"));

		if (!id) {
			if (!sp_err_is(&SupervisorError))
				return -1;

			sp_eprint("spear-supervisor: %s", sp_err_msg());
			sp_err_clear();

			return 1;
		}

		sp_print("%s", id);

		return 0;
	}

	if (sp_args_get_bool(args, "stop"))
		return supervisor_stop(supervisor, NULL) < 0 ? -1 : 0;

	if (sp_args_get_bool(args, "step")) {
		supervisor_step(supervisor);

		if (sp_err())
			return -1;

		text = local_supervisor_render_status(supervisor_status(supervisor));

		if (!text)
			return -1;

		sp_print("%s", text);

		return 0;
	}

	if (sp_args_get_bool(args, "run")) {
		/* A SIGTERM during the run ends it as a durable operator stop. */

		struct supervisor_run_opts run = { .stop_when = stop_requested, .stop_when_ctx = stop };

		controller = supervisor_run(supervisor, &run);

		if (!controller)
			return -1;

		text = local_supervisor_render_status(supervisor_status(supervisor));

		if (!text)
			return -1;

		sp_print("%s", text);

		return sp_streq(controller, LOCAL_SUPERVISOR_CTRL_DONE) ||
		       sp_streq(controller, LOCAL_SUPERVISOR_CTRL_STOPPED) ? 0 : 1;
	}

	sp_args_error(parser, "nothing to do: give --status, --journal, --step, --run, "
		      "--review or --stop");

	return -1;
}

/**
 * @brief Declares the command line of the program.
 *
 * @return The parser.
 */

static struct sp_args *build_parser(void)
{
	const char *model = sp_env_get("SPEAR_MODEL_NAME", NULL);
	struct sp_args *parser;

	if (!model || !*model) {
		const char *fallback = sp_env_get("SPEAR_SUPERVISOR_OPENAI_MODEL", NULL);

		model = fallback;
	}

	parser = sp_args_new(SP_TEMP(struct sp_args_parser_opt, {
		.prog = "spear-supervisor",
		.description = "Drive an operator-authored plan over a bridge-driven SPEAR "
			       "session, one authorized item at a time." }));
	sp_args_add(parser, "plan", SP_TEMP(struct sp_args_opt, {
		.help = "the operator's plan JSON document" }));
	sp_args_add(parser, "--state-dir", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_env_get("SPEAR_STATE_DIR", "/state")) }));
	sp_args_add(parser, "--url", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_env_get("SPEAR_BRIDGE_URL", bridge_watch_default_url())) }));
	sp_args_add(parser, "--interval", SP_TEMP(struct sp_args_opt, { .dflt = spv_float(5.0),
		.type = &sp_args_type_float,
		.help = "seconds between polls in --run" }));
	sp_args_add(parser, "--step", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "advance the state machine by one transition, then stop" }));
	sp_args_add(parser, "--run", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "run to done or blocked, with bounded polling" }));
	sp_args_add(parser, "--status", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE, .help = "print the persisted state and exit" }));
	sp_args_add(parser, "--journal", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE, .help = "print the step journal and exit" }));
	sp_args_add(parser, "--review", SP_TEMP(struct sp_args_opt, {
		.choices = sp_args_choices("accept", "refuse", NULL),
		.help = "the operator's verdict on the item awaiting review" }));
	sp_args_add(parser, "--reviewer", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str("predicate"),
		.choices = sp_args_choices("predicate", "local", "openai", NULL),
		.help = "who judges a finished turn: the plan's own predicate (default), the "
			"local model at --api-base (SPEAR_API_BASE), or the OpenAI API with an "
			"operator-configured key (SPEAR_SUPERVISOR_OPENAI_API_KEY -- transmits "
			"the selected evidence to OpenAI, separate API usage); an unavailable "
			"review parks the item for the operator" }));
	sp_args_add(parser, "--api-base", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_env_get("SPEAR_API_BASE", NULL)), .dflt_set = true,
		.help = "the local OpenAI-compatible endpoint for --reviewer local (default "
			"SPEAR_API_BASE)" }));
	sp_args_add(parser, "--repair", SP_TEMP(struct sp_args_opt, {
		.choices = sp_args_choices("local", "openai", NULL),
		.help = "the bounded-recovery repair architect for opt-in items "
			"(max_attempts > 1): 'local' asks the operator's own loopback endpoint "
			"(--api-base / SPEAR_API_BASE, --model) for one scoped corrective "
			"instruction per eligible failure -- no credential, no cloud, same "
			"explicit-model rules as --reviewer local. 'openai' asks the explicitly "
			"selected API provider (SPEAR_SUPERVISOR_OPENAI_API_KEY in the "
			"controller's environment, model via --model or "
			"SPEAR_SUPERVISOR_OPENAI_MODEL; a minimal redacted projection of the "
			"failed turn's evidence is transmitted off the machine, with separate "
			"API usage). Without it, or for any item that did not opt in, no retry "
			"is ever requested." }));
	sp_args_add(parser, "--model", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(model), .dflt_set = true,
		.help = "the model the endpoint serves (--reviewer local) or the model called "
			"against the API (--reviewer openai: SPEAR_SUPERVISOR_OPENAI_MODEL when "
			"not given)" }));
	sp_args_add(parser, "--stop", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE, .help = "record an explicit operator stop" }));

	return parser;
}

/**
 * @brief Reports a pending error of the run and gives its exit code.
 *
 * @return 2 for a reviewer configuration, 4 for an unreachable bridge, 130 for an
 *         interrupt, the usage error's code, else 1.
 */

static int report_error(void)
{
	int code = 1;

	if (sp_err_is(&SystemExit))
		return sp_args_exit_code();

	if (sp_err_is(&ReviewConfigError)) {
		/* Refused before any call, by name. */

		sp_eprint("spear-supervisor: %s", sp_err_msg());
		code = 2;
	} else if (sp_err_is(&SupervisorError)) {
		sp_eprint("spear-supervisor: %s", sp_err_msg());
	} else if (sp_err_is(&BridgeUnreachable)) {
		sp_eprint("spear-supervisor: %s", sp_err_msg());
		code = 4;
	} else if (sp_err_is(&WatchError)) {
		sp_eprint("spear-supervisor: %s", sp_err_msg());
	} else if (sp_err_is(&KeyboardInterrupt)) {
		sp_eprint("spear-supervisor: interrupted (the run is durable; resume with --run)");
		code = 130;
	} else {
		sp_eprint("%s", sp_err_format());
	}

	sp_err_clear();

	return code;
}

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

int local_supervisor_main(int argc, char **argv)
{
	static int stop;
	struct worker_lease *lease = NULL;
	struct sp_args *parser;
	struct journal *journal;
	sp_val *args, *plan;
	int code;

	/*
	 * A SIGTERM is an ask to end: the run is durable, so it is recorded as
	 * an explicit operator stop, checked before every step. A Ctrl-C keeps
	 * its own meaning: interrupted, resumable, not a stop.
	 */

	sp_sigint_install();

	if (!sp_signal_handle(SIGTERM, request_stop, &stop))
		sp_err_clear();

	parser = build_parser();
	args = sp_args_parse_argv(parser, argc, argv);

	if (!args)
		return sp_args_exit_code();

	journal = journal_new(sp_path_div(sp_args_get_str(args, "state_dir"), "supervisor", NULL),
			      NULL, NULL);

	if (!journal) {
		sp_eprint("%s", sp_err_format());
		sp_err_clear();

		return 1;
	}

	plan = local_supervisor_load_plan(sp_args_get_str(args, "plan"));

	if (!plan) {
		if (!sp_err_is(&PlanError))
			return report_error();

		sp_eprint("spear-supervisor: %s", sp_err_msg());
		sp_err_clear();

		return 2;
	}

	if (journal_acquire(journal) < 0) {
		if (!sp_err_is(&SupervisorLockError))
			return report_error();

		sp_eprint("spear-supervisor: %s", sp_err_msg());
		sp_err_clear();

		return 3;
	}

	code = run_action(parser, args, journal, plan, &lease, &stop);

	if (code < 0)
		code = report_error();

	if (lease && worker_lease_release(lease) < 0 && code == 0)
		code = report_error();

	if (journal_release(journal) < 0 && code == 0)
		code = report_error();

	sp_err_clear();

	return code;
}
