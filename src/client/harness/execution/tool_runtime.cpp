/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The command runner and the audit log of SPEARKA tool execution.
 *
 * ToolRuntimeCommandRunner runs an authorized argv as a direct child of
 * SPEARKA, in the workspace; AuditLogger records every mutating tool attempt.
 * Isolation and privileges are the container's: the runner confines nothing.
 */

#include <client/harness/execution/tool_runtime.h>

#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <client/harness/execution/session_scratch.h>
#include <client/runtime/cancellation.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

extern char **environ;

/**
 * @brief Creates a command runner.
 *
 * @param opts  Overrides; NULL for the defaults.
 * @return The runner.
 */

ToolRuntimeCommandRunner *ToolRuntimeCommandRunner::create(const struct tool_runtime_command_runner_opts *opts)
{
	ToolRuntimeCommandRunner *self = SP_NEW(ToolRuntimeCommandRunner);
	static const struct tool_runtime_command_runner_opts defaults = {};

	if (!opts)
		opts = &defaults;

	self->timeout_seconds = opts->timeout_seconds ? opts->timeout_seconds : 45;
	self->max_output_chars = opts->max_output_chars ? opts->max_output_chars : 10000;

	return self;
}

/**
 * @brief Seconds of a clock that never goes backwards, for deadlines.
 *
 * @return The time, with sub-second precision.
 */

static double monotonic_time(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Decodes captured bytes and keeps the first `max` code points.
 *
 * @param data  Bytes; NULL for none.
 * @param len   Number of bytes.
 * @param max   Bound in code points.
 * @return The text.
 */

static char *decoded_head(const char *data, size_t len, int64_t max)
{
	return sp_cpslice(tool_primitives_decode_command_output((const uint8_t *)data, len), 0,
			  max);
}

/*
 * The GitLab token as git asks for it over HTTPS: read when git asks, from
 * the variable or the file the operator configured, so that it is never in
 * an argv, a configuration value or a log.
 */

#define GITLAB_CREDENTIAL_HELPER                                                      \
	"!f() { test \"$1\" = get || return 0; echo username=oauth2; "                \
	"if test -n \"$SPEARKA_GITLAB_TOKEN\"; then echo \"password=$SPEARKA_GITLAB_TOKEN\"; " \
	"else echo \"password=$(cat \"$SPEARKA_GITLAB_TOKEN_FILE\")\"; fi; }; f"

/**
 * @brief Gives the value of a variable of a "KEY=VALUE" list.
 *
 * @param env   The list.
 * @param name  The variable.
 * @return The value; NULL when the list does not set it.
 */

static const char *env_get(const Strv *env, const char *name)
{
	const char *prefix = sp_cat(name, "=", NULL);

	for (size_t i = 0; i < env->len; i++) {
		if (sp_startswith(env->items[i], prefix))
			return env->items[i] + strlen(prefix);
	}

	return NULL;
}

/**
 * @brief Adds git's non-interactive defaults and the GitLab credential to an environment.
 *
 * Nothing already set is replaced: a variable set by the operator, or by
 * the command itself, wins. git then never waits on a terminal, an editor
 * or a pager it cannot have. The editor default is GIT_EDITOR, which an
 * interactive rebase's todo list falls back to as well.
 *
 * The configuration goes through GIT_CONFIG_COUNT, after any entries it
 * already holds.
 *
 * @param env  The "KEY=VALUE" list, completed in place.
 */

static void git_defaults(Strv *env)
{
	static const char *const defaults[] = { "GIT_TERMINAL_PROMPT=0", "GIT_EDITOR=true",
						"GIT_PAGER=cat", "PAGER=cat", NULL };
	const char *count_text = env_get(env, "GIT_CONFIG_COUNT");
	const char *base, *token, *token_file;
	int64_t count = 0;
	Match *host;

	for (size_t i = 0; defaults[i]; i++) {
		if (!env_get(env, sp_split(defaults[i], "=")->items[0]))
			env->push(defaults[i]);
	}

	token = env_get(env, "SPEARKA_GITLAB_TOKEN");
	token_file = env_get(env, "SPEARKA_GITLAB_TOKEN_FILE");

	if (sp_empty(token) && sp_empty(token_file))
		return;

	if (count_text && (!sp_parse_int(count_text, &count) || count < 0))
		return;

	base = sp_strip(sp_or(env_get(env, "SPEARKA_GITLAB_BASE_URL"), ""));
	host = Re::match_p("https://[^/?#@\\s]+", 0, sp_empty(base) ? "https://gitlab.com" : base);

	if (!host)
		return;

	env->push(sp_fmt("GIT_CONFIG_KEY_%lld=credential.%s.helper", (long long)count,
			 Match::group(host, 0)));
	env->push(sp_fmt("GIT_CONFIG_VALUE_%lld=%s", (long long)count, GITLAB_CREDENTIAL_HELPER));

	for (size_t i = env->len; i-- > 0;) {
		if (sp_startswith(env->items[i], "GIT_CONFIG_COUNT="))
			env->pop((int64_t)i);
	}

	env->push(sp_fmt("GIT_CONFIG_COUNT=%lld", (long long)count + 1));
}

/**
 * @brief SPEARKA's environment, with TMPDIR set to the session's scratch and git's defaults.
 *
 * @return The "KEY=VALUE" list a spawn takes.
 */

Strv *tool_runtime_command_env(void)
{
	const char *scratch = session_scratch_directory(true);
	Strv *env = Strv::create();
	char **entry;

	for (entry = environ; entry && *entry; entry++) {
		if (!scratch || !sp_startswith(*entry, "TMPDIR="))
			env->push(*entry);
	}

	if (scratch)
		env->push(sp_cat("TMPDIR=", scratch, NULL));

	git_defaults(env);

	return env;
}

/**
 * @brief Stops the command's whole process group: SIGTERM, then SIGKILL.
 *
 * The pipes are then only closed, never read to their end: a descendant that
 * left the group may still hold them, and every wait here stays bounded.
 *
 * @param process  The group leader.
 */

static void stop_group(Popen *process)
{
	process->killpg(SIGTERM);
	sp_err_clear();
	process->wait(1);
	sp_err_clear();
	process->killpg(SIGKILL);
	sp_err_clear();
	process->wait(1);
	sp_err_clear();
	Popen::stdout_close(process);
	Popen::stderr_close(process);
}

/**
 * @brief Runs a pre-classified argv in the workspace's primary root.
 *
 * The descendants a command leaves behind in its group are killed once it
 * exits, so a background job cannot hold the pipes open past the command.
 *
 * @param workspace     Workspace the command runs in; NULL for the current
 *                      directory.
 * @param argv          Command, already classified and authorized.
 * @param cancellation  Token polled before and during the run; NULL for none.
 * @return The result: "ok", "failed", "timeout" or "cancelled", with the
 *         decoded and bounded output; NULL with a pending error on failure.
 * @exception ValueError when `argv` is empty.
 */

ToolResult *ToolRuntimeCommandRunner::run(const Workspace *workspace, const Strv *argv,
					  CancellationToken *cancellation)
{
	struct sp_proc_opts spawn = { 0 };
	struct sp_proc_result *completed;
	ToolResult *result;
	Popen *process;
	double deadline, remaining;
	bool leader_done = false;

	if (!argv || !argv->len)
		return static_cast<ToolResult*>(sp_raise(&ValueError, "command argv is empty"));

	if (cancellation && CancellationToken::is_cancelled(cancellation))
		return ToolResult::create("cancelled", "command cancelled before execution");

	spawn.cwd = workspace ? workspace->root : NULL;
	spawn.env = tool_runtime_command_env();
	spawn.stdin_mode = SP_PROC_DEVNULL;
	spawn.stdout_mode = SP_PROC_PIPE;
	spawn.stderr_mode = SP_PROC_PIPE;
	spawn.start_new_session = true;
	process = Popen::create(argv, &spawn);

	if (!process) {
		if (!sp_err_is(&OSError))
			return NULL;

		result = ToolResult::create("failed", sp_fmt("command could not start: %s",
							       sp_err_msg()));
		sp_err_clear();

		return result;
	}

	deadline = monotonic_time() + (double)this->timeout_seconds;

	for (;;) {
		if (cancellation && CancellationToken::is_cancelled(cancellation)) {
			stop_group(process);

			return ToolResult::create("cancelled", "command cancelled");
		}

		remaining = deadline - monotonic_time();

		if (remaining <= 0) {
			stop_group(process);

			return ToolResult::create("timeout", sp_fmt("command timed out after %llds",
								  (long long)this->timeout_seconds));
		}

		completed = Popen::communicate(process, NULL, 0, remaining > 0.1 ? 0.1 : remaining);

		if (!completed)
			return NULL;

		if (!completed->timed_out)
			break;

		if (!leader_done && Popen::poll(process)) {
			leader_done = true;
			process->killpg(SIGKILL);
			sp_err_clear();
		}
	}

	result = ToolResult::create(completed->returncode == 0 ? "ok" : "failed",
				    completed->returncode == 0 ? "command completed"
							       : "command failed");
	result->stdout = decoded_head(completed->out, completed->out_len, this->max_output_chars);
	result->stderr = decoded_head(completed->err, completed->err_len, this->max_output_chars);
	result->exit_code = spv_int(completed->returncode);

	return result;
}

/**
 * @brief Tells whether SPEARKA runs in a container, where commands are confined
 *        by the container runtime.
 *
 * @return true when /.dockerenv or /run/.containerenv exists.
 */

bool tool_runtime_in_container(void)
{
	return sp_fs_exists("/.dockerenv") || sp_fs_exists("/run/.containerenv");
}

/**
 * @brief Creates an audit logger; nothing is opened or created yet.
 *
 * @param log_path  File the records are appended to.
 * @return The logger.
 */

AuditLogger *AuditLogger::create(const char *log_path)
{
	AuditLogger *self = SP_NEW(AuditLogger);

	self->log_path = sp_path_pure(log_path);

	return self;
}

/**
 * @brief Reduces a command line to its program name and argument count.
 *
 * Secret assignments are redacted first, and leading KEY=value assignments
 * dropped, so that no environment value reaches the audit metadata.
 *
 * @param command  Command line; NULL or "" for none.
 * @return "<program> (<n> args)", "[complex command]" when the line does not
 *         split, or NULL when there is no command; NULL with a pending error
 *         on failure.
 */

static char *command_summary(const char *command)
{
	Strv *argv;
	char *redacted;
	size_t first = 0;

	if (sp_empty(command))
		return NULL;

	redacted = Re::sub_p("(?i)\\b(api[_-]?key|token|password|secret)\\s*=\\s*[^\\s]+", 0,
			       "\\1=[REDACTED]", command, 0);

	if (!redacted)
		return NULL;

	argv = sp_shlex_split(redacted);

	if (!argv) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return (char*)"[complex command]";
	}

	while (first < argv->len &&
	       Re::match_p("^[A-Za-z_][A-Za-z0-9_]*=", 0, argv->items[first]))
		first++;

	if (first == argv->len)
		return NULL;

	return sp_fmt("%s (%lld args)", sp_path_name(argv->items[first]),
		      (long long)(argv->len - first - 1));
}

/**
 * @brief The current time in UTC, in ISO 8601 with its offset.
 *
 * Microseconds are written only when they are not zero.
 *
 * @return "YYYY-MM-DDTHH:MM:SS[.ffffff]+00:00".
 */

static char *utc_now_iso(void)
{
	struct timespec ts;
	struct tm tm;
	char date[32];
	long micro;

	clock_gettime(CLOCK_REALTIME, &ts);
	gmtime_r(&ts.tv_sec, &tm);
	strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &tm);
	micro = ts.tv_nsec / 1000;

	if (micro)
		return sp_fmt("%s.%06ld+00:00", date, micro);

	return sp_fmt("%s+00:00", date);
}

/**
 * @brief The sorted values of a capability set, as a JSON list.
 *
 * @param capabilities  Capability values; NULL for none.
 * @return The list.
 */

static sp_val *sorted_capabilities(const Set *capabilities)
{
	return spv_from_strv(capabilities ? capabilities->sorted() : Strv::create());
}

/**
 * @brief Records an attempted mutation without content, output or environment.
 *
 * One JSON object per line, keys sorted, non-ASCII text kept as it is. Paths
 * are written relative to the workspace, or as "[rejected path]" when the
 * workspace refuses them. A command is reduced to its program name and its
 * argument count, after secret assignments and leading variable assignments
 * are removed; the summary is cut to 500 characters.
 *
 * @param action     Name of the attempted action.
 * @param mode       Execution mode in force.
 * @param workspace  Workspace the paths are labelled against.
 * @param approved   Bool, or NULL when no approval was asked.
 * @param result     Outcome of the attempt.
 * @param opts       Further metadata; NULL for none.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the log directory or file cannot be written.
 */

int AuditLogger::record_mutation(const char *action, enum execution_mode mode,
				 const Workspace *workspace, sp_val *approved,
				 const ToolResult *result,
				 const struct audit_logger_record_mutation_opts *opts) const
{
	static const struct audit_logger_record_mutation_opts defaults = {};
	sp_val *relative_paths = spv_list();
	sp_val *record, *required, *granted;
	char *summary, *line;
	size_t i;

	if (!opts)
		opts = &defaults;

	for (i = 0; opts->paths && i < opts->paths->len; i++) {
		char *label = workspace->relative(opts->paths->items[i]);

		if (!label) {
			if (!sp_err_is(&PathPolicyError))
				return -1;

			sp_err_clear();
			label = (char*)"[rejected path]";
		}

		spv_append(relative_paths, spv_str(label));
	}

	summary = command_summary(opts->command);

	if (!summary && sp_err())
		return -1;

	required = sorted_capabilities(opts->required_capabilities);
	granted = sorted_capabilities(opts->granted_capabilities);
	record = spv_dict_of("ts", spv_str(utc_now_iso()),
			     "action", spv_str(action),
			     "mode", spv_str(execution_mode_str(mode)),
			     "workspace", spv_str("."),
			     "paths", relative_paths,
			     "command", summary ? spv_str(summary) : NULL,
			     "approved", approved,
			     "status", spv_str(result->status),
			     "summary", spv_str(sp_cpslice(result->summary, 0, 500)),
			     "required_capabilities", required,
			     "granted_capabilities", granted,
			     NULL);

	if (sp_fs_mkdir(sp_path_parent(this->log_path), 0777, true, true) < 0)
		return -1;

	line = sp_json_dumps_ex(record, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	if (!line)
		return -1;

	return sp_fs_append_text(this->log_path, sp_cat(line, "\n", NULL));
}
