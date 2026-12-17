/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The project's own checks: its bench, build verification, normative check.
 */

#include <client/cli/project_checks.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>

#include <client/agent/integration/agent_context.h>
#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/knowledge_layers.h>
#include <client/cli/session_workspace.h>
#include <client/evidence/agent_recording.h>
#include <client/evidence/project_build.h>
#include <client/evidence/verification.h>
#include <client/harness/sandbox/resource_control.h>
#include <client/harness/sandbox/sandbox.h>
#include <client/harness/sandbox/tool_runtime.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_primitives.h>
#include <client/runtime/cancellation.h>
#include <client/state/tracing.h>
#include <client/task/task_contract_runner.h>

static bool verify_timeout_ready;
static int64_t verify_timeout;
static ToolRuntimeCommandRunner *verify_runner;

/**
 * @brief Reads an environment switch: on for 1, true, yes or on, in any case.
 *
 * @param name  Variable name.
 * @return The switch.
 */

static bool env_switch(const char *name)
{
	char *value = sp_lower(sp_strip(sp_env_get(name, "")));

	return sp_streq(value, "1") || sp_streq(value, "true") || sp_streq(value, "yes") ||
	       sp_streq(value, "on");
}

/**
 * @brief Builds a set of capability values.
 *
 * @param write  Grants workspace write beside reading and complex shell.
 * @return The set.
 */

static Set *check_capabilities(bool write)
{
	Set *set = Set::create();

	Set::add(set, tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_FILESYSTEM_READ));

	if (write)
		Set::add(set, tool_primitives_capability_str(
					TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE));

	Set::add(set, tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_SHELL_COMPLEX));

	return set;
}

/**
 * @brief Tells whether an exit status is absent or zero.
 *
 * @param exit_code  An int, or NULL.
 * @return true for NULL and for 0.
 */

static bool exit_none_or_zero(const sp_val *exit_code)
{
	return !exit_code || spv_eq(exit_code, spv_int(0));
}

/**
 * @brief Gives the bench directories of the knowledge layers that exist.
 *
 * @return benches/ of each of the session's layers that has one, lowest
 *         first.
 */

Strv *project_checks_bench_dirs(void)
{
	Strv *roots = knowledge_layers_roots();
	Strv *dirs = Strv::create();
	size_t i;

	for (i = 0; i < roots->len; i++) {
		char *dir = sp_path_join(roots->items[i], KNOWLEDGE_LAYERS_BENCHES, NULL);

		if (sp_fs_is_dir(dir))
			dirs->push(dir);
	}

	return dirs;
}

/**
 * @brief Gives the acceptance command the session's project declares.
 *
 * @return The "bench" entry of the project's declaration, or NULL.
 */

sp_val *project_checks_project_bench(void)
{
	sp_val *projects = corpus_registry_load_projects();

	SP_PROPAGATE(NULL);

	return spv_get(spv_get(projects, session_workspace_project()), "bench");
}

/**
 * @brief Reads one declared command, several, or none as a list.
 *
 * @param value  A string, a list, or anything else.
 * @return The commands.
 */

Strv *project_checks_as_list(const sp_val *value)
{
	if (spv_is_str(value))
		return Strv::of(spv_as_str(value), NULL);

	if (spv_is_list(value))
		return spv_to_strv(value);

	return Strv::create();
}

/**
 * @brief Names the kind of a value as an error message does.
 *
 * @param value  The value.
 * @return The type name.
 */

static const char *kind_name(const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	case SPV_PTR:
		return "object";
	default:
		return "NoneType";
	}
}

/**
 * @brief Resolves the declared bench to something runnable.
 *
 * A bare name is looked up in the bench directory and becomes its absolute
 * path, so that nothing has to live in the project. Anything else is passed
 * through as a shell command, which keeps a project-owned script possible.
 *
 * @return The command, or NULL when the project declares no bench; NULL
 *         with a pending error.
 * @exception TypeError when the declaration is neither empty nor a string.
 */

char *project_checks_bench_command(void)
{
	sp_val *declared = project_checks_project_bench();
	char *candidate;

	SP_PROPAGATE(NULL);

	if (!spv_truthy(declared))
		return NULL;

	if (!spv_is_str(declared))
		return static_cast<char*>(sp_raise(&TypeError,
				"join() argument must be str, bytes, or os.PathLike object, "
				"not '%s'",
				kind_name(declared)));

	candidate = knowledge_layers_find(knowledge_layers_roots(),
					  sp_fmt("%s/%s", KNOWLEDGE_LAYERS_BENCHES, spv_as_str(declared)));

	return candidate ? candidate : sp_strdup(spv_as_str(declared));
}

/**
 * @brief Gives the time limit of a project verification, in seconds.
 *
 * @return The limit; 0 with a pending error when the variable is not an integer.
 * @exception ValueError when SPEAR_PROJECT_VERIFY_TIMEOUT is not an integer.
 */

int64_t project_checks_project_verify_timeout(void)
{
	if (!verify_timeout_ready) {
		int64_t value = sp_to_int(sp_env_get("SPEAR_PROJECT_VERIFY_TIMEOUT", "900"));

		SP_PROPAGATE(0);

		verify_timeout = value;
		verify_timeout_ready = true;
	}

	return verify_timeout;
}

/**
 * @brief Tells whether a `tests/` package may be taken as how the tree is tested.
 *
 * @return The setting.
 */

bool project_checks_infer_test_command(void)
{
	static bool ready, value;

	if (!ready) {
		value = env_switch("SPEAR_INFER_TEST_COMMAND");
		ready = true;
	}

	return value;
}

/**
 * @brief Gives the command runner of the project's verifications.
 *
 * @return The runner; NULL with a pending error.
 */

ToolRuntimeCommandRunner *project_checks_project_verify_runner(void)
{
	if (!verify_runner) {
		struct bubblewrap_sandbox_opts sandbox_opts = { 0 };
		struct tool_runtime_command_runner_opts runner_opts = { 0 };
		int64_t timeout = project_checks_project_verify_timeout();
		ToolRuntimeCommandRunner *runner;

		SP_PROPAGATE(NULL);

		sandbox_opts.timeout_seconds = timeout;
		runner_opts.sandbox = BubblewrapSandbox::create(&sandbox_opts);
		runner_opts.sandbox->timeout_seconds = timeout;
		runner_opts.timeout_seconds = timeout;
		runner = ToolRuntimeCommandRunner::create(&runner_opts);
		runner->timeout_seconds = timeout;
		verify_runner = runner;
	}

	return verify_runner;
}

/**
 * @brief Tells whether the operator accepted running verifications on the host.
 *
 * @return The setting.
 */

bool project_checks_project_verify_on_host(void)
{
	static bool ready, value;

	if (!ready) {
		value = env_switch("SPEAR_PROJECT_VERIFY_ON_HOST");
		ready = true;
	}

	return value;
}

/**
 * @brief Runs one of the project's own verification commands, confined.
 *
 * Running on the host is never a fallback: a sandbox that cannot be
 * established is a verification that did not happen.
 *
 * @param command  The shell command; an empty one passes without running.
 * @param detail   Receives "" on success, the summarised output of a failure,
 *                 or why nothing ran.
 * @return "passed", "failed" or "not_run"; NULL with a pending error.
 */

const char *project_checks_verify_project_command(const char *command, const char **detail)
{
	ToolRuntimeCommandRunner *runner;
	ExecutionProfile *profile;
	ToolResult *availability;
	ToolResult *result;
	Workspace *workspace;
	const char *output;
	char *summary;

	*detail = "";

	if (sp_empty(command))
		return "passed";

	if (project_checks_project_verify_on_host()) {
		int64_t timeout = project_checks_project_verify_timeout();
		const char *text = "";
		bool ok;

		SP_PROPAGATE(NULL);

		ok = project_build_run(command, session_workspace_project_root(), (double)timeout,
				       &text);
		SP_PROPAGATE(NULL);
		*detail = text;

		return ok ? "passed" : "failed";
	}

	workspace = session_workspace_workspace();

	if (!workspace) {
		*detail = "no workspace boundary for project verification "
			  "(set SPEAR_PROJECT_VERIFY_ON_HOST=1 to accept "
			  "running it unconfined)";

		return "not_run";
	}

	profile = execution_profile_from_capabilities(check_capabilities(true), NULL, NULL);

	if (!profile)
		return NULL;

	runner = project_checks_project_verify_runner();

	if (!runner)
		return NULL;

	availability = runner->ensure_sandbox(workspace, profile);

	if (!availability)
		return NULL;

	if (!availability->ok()) {
		*detail = sp_fmt("%s — project verification did "
				 "not run (set SPEAR_PROJECT_VERIFY_ON_HOST=1 to "
				 "accept running it unconfined)",
				 availability->summary);

		return "not_run";
	}

	result = runner->run_sandboxed(workspace, tool_primitives_shell_argv(command, true), profile,
		availability, NULL);

	if (!result)
		return NULL;

	if (sp_streq(result->status, "cancelled")) {
		*detail = result->summary;

		return "not_run";
	}

	if (sp_streq(result->status, "ok") && exit_none_or_zero(result->exit_code))
		return "passed";

	output = sp_cat(sp_or(result->stdout, ""), sp_or(result->stderr, ""), NULL);
	summary = project_build_summarize(sp_empty(output) ? result->summary : output);

	if (result->exit_code)
		summary = sp_fmt("%s\n(exit status %s)", summary, spv_to_str(result->exit_code));

	*detail = summary;

	return "failed";
}

/**
 * @brief Executes a declared check in a sandbox where the source is read-only.
 *
 * Unlike the project verifier, never infers exit 0 from the status alone and
 * never falls back to the host. Builds may use the sandbox's temporary
 * storage, but must not change the delivered source.
 *
 * @param command       The shell command.
 * @param cancellation  Token of the turn, or NULL.
 * @return The run; NULL with a pending error.
 */

CheckRun *project_checks_run_task_contract_check(const char *command,
							 CancellationToken *cancellation)
{
	Workspace *workspace = session_workspace_workspace();
	ToolRuntimeCommandRunner *runner;
	ExecutionProfile *profile;
	ToolResult *availability;
	ToolResult *result;
	sp_val *code;

	if (!workspace)
		return CheckRun::create(CHECK_RUN_STATUS_BLOCKED, NULL,
				     "no workspace boundary for task contract");

	if (cancellation && CancellationToken::is_cancelled(cancellation))
		return CheckRun::create(CHECK_RUN_STATUS_BLOCKED, NULL, "check cancelled");

	profile = execution_profile_from_capabilities(check_capabilities(false), NULL, NULL);

	if (!profile)
		return NULL;

	runner = project_checks_project_verify_runner();

	if (!runner)
		return NULL;

	availability = runner->ensure_sandbox(workspace, profile);

	if (!availability)
		return NULL;

	if (!availability->ok())
		return CheckRun::create(CHECK_RUN_STATUS_BLOCKED, NULL, "sandbox unavailable");

	result = runner->run_sandboxed(workspace, tool_primitives_shell_argv(command, true), profile,
		availability, cancellation);

	if (!result)
		return NULL;

	code = result->exit_code;

	if (sp_streq(result->status, "ok") && spv_is_int(code) && spv_as_int(code, 0) == 0)
		return CheckRun::create(CHECK_RUN_STATUS_COMPLETED, code, NULL);

	if (sp_streq(result->status, "failed") && spv_is_int(code) && spv_as_int(code, 0) > 0 &&
	    spv_as_int(code, 0) != 126 && spv_as_int(code, 0) != 127)
		return CheckRun::create(CHECK_RUN_STATUS_COMPLETED, code, NULL);

	return CheckRun::create(CHECK_RUN_STATUS_BLOCKED, NULL,
			     sp_fmt("check did not produce a trustworthy completed exit status "
				    "(%s)",
				    result->status));
}

/**
 * @brief Runs a normative check on the host, when the operator accepted that.
 *
 * @param command    The shell command.
 * @param exit_code  Receives the exit status as an int, or NULL when there is none.
 * @param output     Receives the command's output, or why nothing ran.
 * @return "PASSED", "FAILED" or "ERROR"; NULL with a pending error.
 */

static const char *run_normative_check_on_host(const char *command, sp_val **exit_code,
					       const char **output)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *done;
	int64_t timeout = project_checks_project_verify_timeout();

	SP_PROPAGATE(NULL);

	opts.cwd = session_workspace_project_root();
	opts.timeout = (double)timeout;
	opts.capture_output = true;
	opts.text = true;
	done = sp_proc_run(Strv::of("bash", "-lc", command, NULL), &opts);

	if (!done) {
		if (!sp_err_is(&OSError) && !sp_err_is(&SubprocessError))
			return NULL;

		*output = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
		sp_err_clear();

		return "ERROR";
	}

	if (done->timed_out) {
		*output = sp_fmt("timed out after %llds", (long long)timeout);

		return "ERROR";
	}

	*output = sp_cat(sp_or(done->out, ""), sp_or(done->err, ""), NULL);
	*exit_code = spv_int(done->returncode);

	if (done->returncode == 0)
		return "PASSED";

	return done->returncode == 126 || done->returncode == 127 ? "ERROR" : "FAILED";
}

/**
 * @brief Runs a project check bound to a normative provision, confined.
 *
 * The same boundary as the project's own verification, with the outcome kept
 * apart from the infrastructure: a command that could not be found or
 * started, or that timed out, is an ERROR and says nothing about the
 * provision.
 *
 * @param command    The shell command.
 * @param exit_code  Receives the exit status as an int, or NULL when there is none.
 * @param output     Receives the command's output, or why nothing ran.
 * @return "PASSED", "FAILED", "NOT_RUN" or "ERROR"; NULL with a pending error.
 */

const char *project_checks_run_normative_check(const char *command, sp_val **exit_code,
					       const char **output)
{
	ToolRuntimeCommandRunner *runner;
	ExecutionProfile *profile;
	ToolResult *availability;
	ToolResult *result;
	Workspace *workspace;
	const char *text;

	*exit_code = NULL;
	*output = "";

	if (project_checks_project_verify_on_host())
		return run_normative_check_on_host(command, exit_code, output);

	workspace = session_workspace_workspace();

	if (!workspace) {
		*output = "no workspace boundary for project checks";

		return "NOT_RUN";
	}

	profile = execution_profile_from_capabilities(check_capabilities(true), NULL, NULL);

	if (!profile)
		return NULL;

	runner = project_checks_project_verify_runner();

	if (!runner)
		return NULL;

	availability = runner->ensure_sandbox(workspace, profile);

	if (!availability)
		return NULL;

	if (!availability->ok()) {
		*output = availability->summary;

		return "NOT_RUN";
	}

	result = runner->run_sandboxed(workspace, tool_primitives_shell_argv(command, true), profile,
		availability, NULL);

	if (!result)
		return NULL;

	text = sp_cat(sp_or(result->stdout, ""), sp_or(result->stderr, ""), NULL);

	if (sp_streq(result->status, "cancelled")) {
		*output = result->summary;

		return "NOT_RUN";
	}

	if (sp_streq(result->status, "ok") && exit_none_or_zero(result->exit_code)) {
		*exit_code = spv_int(0);
		*output = text;

		return "PASSED";
	}

	if (sp_streq(result->status, "failed") && result->exit_code &&
	    !spv_eq(result->exit_code, spv_int(126)) && !spv_eq(result->exit_code, spv_int(127))) {
		*exit_code = result->exit_code;
		*output = text;

		return "FAILED";
	}

	*exit_code = result->exit_code;
	*output = sp_empty(text) ? result->summary : text;

	return "ERROR";
}

/**
 * @brief Builds the metadata of a bench span that reached no verdict.
 *
 * @return {"kind": "project_bench", "verdict": None}.
 */

static sp_val *no_verdict_metadata(void)
{
	sp_val *metadata = spv_dict_of("kind", spv_str("project_bench"), NULL);

	spv_set(metadata, "verdict", NULL);

	return metadata;
}

/**
 * @brief Records the evidence of a bench run in the turn, when there is one.
 *
 * @param agent_context  The turn's agent context, or NULL.
 * @param executed       Whether the bench ran.
 * @param passed         Whether it passed.
 * @param action_id      The action that ran it.
 * @param summary        What to record.
 * @return 0, or -1 with a pending error.
 */

static int record_bench_evidence(AgentContext *agent_context, bool executed, bool passed,
				 const char *action_id, const char *summary)
{
	VerificationEvidence *evidence;

	if (!agent_context)
		return 0;

	evidence = agent_context->verification_policy->project_bench_evidence(agent_context->working_state, executed, passed,
		action_id, NULL, summary);

	if (!evidence)
		return -1;

	return recording_mixin_record_verification(agent_context, evidence);
}

/**
 * @brief Runs the project's acceptance command and records the verdict.
 *
 * Run by the harness, never offered to the model: it is the judge, so it
 * must not be something the model can talk its way past, mistake for its own
 * work, or edit. No bench declared gives no verdict, not a fabricated pass.
 *
 * @param agent_context  The turn's agent context, or NULL outside any turn.
 * @return A bool, true only on a clean exit; NULL when there is no verdict;
 *         NULL with a pending error.
 */

sp_val *project_checks_run_project_bench(AgentContext *agent_context)
{
	Workspace *session = session_workspace_workspace();
	ToolRuntimeCommandRunner *runner;
	struct trace_fields fields = { 0 };
	ExecutionProfile *profile;
	ToolResult *availability;
	ToolResult *result;
	Workspace *workspace;
	TraceEmitter *trace;
	TraceSpan *span;
	const char *action_id;
	const char *task_id;
	sp_val *metadata;
	Strv *bench_dirs;
	bool verdict;
	size_t i;
	char *cmd;

	cmd = project_checks_bench_command();
	SP_PROPAGATE(NULL);
	runner = session_workspace_command_runner();

	if (sp_empty(cmd) || !session || !runner)
		return NULL;

	task_id = agent_context ? agent_context->task_id() : tracing_new_task_id();
	trace = agent_context ? agent_context->trace : chat_settings_trace();
	action_id = tracing_new_action_id("project_bench");
	fields.action_id = action_id;
	fields.metadata = spv_dict_of("kind", spv_str("project_bench"), "command_configured",
				      spv_bool(true), NULL);
	span = trace->start_span(EVENT_TYPE_VERIFICATION_STARTED,
					EVENT_TYPE_VERIFICATION_FINISHED,
					EVENT_TYPE_VERIFICATION_FINISHED, task_id, &fields);
	SP_PROPAGATE(NULL);

	/*
	 * A layer's benches lie outside the workspace, unless the project's
	 * spear-private is in it, so they must be mounted for the run or the
	 * sandbox cannot see them. The workspace itself must stay writable for a
	 * bench that builds.
	 */

	workspace = session;
	bench_dirs = project_checks_bench_dirs();

	for (i = bench_dirs->len; i > 0; i--) {
		const char *dir = sp_path_realpath(bench_dirs->items[i - 1]);
		const char *root = sp_path_realpath(session->root);

		if (sp_streq(dir, root) || sp_startswith(dir, sp_cat(root, "/", NULL)))
			bench_dirs->pop((int64_t)i - 1);
	}

	if (bench_dirs->len) {
		Strv *extra_roots = session->extra_roots->copy();

		extra_roots->extend(bench_dirs);
		workspace = Workspace::from_path(session->root, session->allow_absolute_paths,
						extra_roots);

		if (!workspace) {
			if (!sp_err_is(&PathPolicyError) && !sp_err_is(&OSError))
				return NULL;

			sp_err_clear();
			fields = (struct trace_fields){
				.status = EVENT_STATUS_FAILED,
				.error_category = "bench_workspace",
				.error_summary = "could not prepare bench workspace",
				.metadata = no_verdict_metadata(),
			};
			span->finish(&fields);

			if (record_bench_evidence(agent_context, false, false, action_id,
						  "bench workspace could not be prepared") < 0)
				return NULL;

			return NULL;
		}
	}

	profile = execution_profile_from_capabilities(check_capabilities(true), NULL, NULL);

	if (!profile)
		return NULL;

	availability = runner->ensure_sandbox(workspace, profile);

	if (!availability)
		return NULL;

	if (!availability->ok()) {
		fields = (struct trace_fields){
			.status = EVENT_STATUS_FAILED,
			.error_category = "sandbox_unavailable",
			.error_summary = availability->summary,
			.metadata = no_verdict_metadata(),
		};
		span->finish(&fields);

		if (record_bench_evidence(agent_context, false, false, action_id,
					  "sandbox unavailable") < 0)
			return NULL;

		return NULL;
	}

	result = runner->run_sandboxed(workspace, tool_primitives_shell_argv(cmd, true), profile, availability,
		NULL);

	if (!result)
		return NULL;

	verdict = sp_streq(result->status, "ok") && exit_none_or_zero(result->exit_code);
	metadata = spv_dict_of("kind", spv_str("project_bench"), "verdict", spv_bool(verdict), NULL);
	spv_set(metadata, "exit_code", result->exit_code);
	spv_set_int(metadata, "stdout_chars", (int64_t)sp_cplen(result->stdout));
	spv_set_int(metadata, "stderr_chars", (int64_t)sp_cplen(result->stderr));
	fields = (struct trace_fields){
		.status = verdict ? EVENT_STATUS_OK : EVENT_STATUS_FAILED,
		.error_category = verdict ? NULL : result->status,
		.error_summary = verdict ? NULL : result->summary,
		.metadata = metadata,
	};
	span->finish(&fields);

	if (record_bench_evidence(agent_context, true, verdict, action_id,
				  verdict ? "project bench passed" : "project bench failed") < 0)
		return NULL;

	return spv_bool(verdict);
}

/**
 * @brief Appends a turn's final answer to the benchmark's answer sink.
 *
 * Off unless SPEAR_BENCH_ANSWER_FILE names a file, which only the benchmark
 * runner does. It exists so that an informative task can be scored on what
 * the run actually answered.
 *
 * @param text  The answer; nothing is written for an empty one.
 */

void project_checks_record_bench_answer(const char *text)
{
	const char *path = sp_env_get("SPEAR_BENCH_ANSWER_FILE", NULL);

	if (sp_empty(path) || sp_empty(text))
		return;

	/* Losing the sink costs the benchmark an oracle, never the turn. */

	if (sp_fs_append_text(path, sp_cat(sp_rstrip(text), "\n", NULL)) < 0 &&
	    sp_err_is(&OSError))
		sp_err_clear();
}
