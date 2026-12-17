/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Handlers of the general GitLab tools: gitlab_api, gitlab_graphql and the
 * three reports. The session's gates apply in one place, gitlab_run().
 */

#include <client/cli/session_workspace.h>
#include <client/cli/terminal_ui.h>
#include <client/cli/tool_handlers.h>
#include <client/harness/gitlab_api.h>
#include <client/harness/tool_primitives.h>
#include <common/sp_fs.h>

#define C_TOOL TERMINAL_UI_C_TOOL

static GitlabMrClient *api_client_cache;
static GitlabMrClient *api_client_override;

/**
 * @brief Replaces the client the general GitLab tools use, for tests.
 *
 * @param client  The client; NULL goes back to operator configuration.
 */

void tool_handlers_set_gitlab_api_client(GitlabMrClient *client)
{
	api_client_override = client;
}

/**
 * @brief Builds a handler result with a stated status.
 *
 * @param text    What the model is to read.
 * @param status  The verdict.
 * @param write   The call changed something.
 * @return The result.
 */

static ToolHandlerResult *result_of(const char *text, enum tool_result_status status, bool write)
{
	struct tool_handlers_classified_opts opts = { 0 };

	opts.has_status = true;
	opts.status = status;
	opts.mutation = write && status == TOOL_RESULT_STATUS_OK;

	return tool_handlers_classified_handler_result(text, &opts);
}

/**
 * @brief One GitLab operation, run once every gate has passed.
 *
 * @param ctx     The caller's state.
 * @param client  The client.
 * @param ok      Receives whether the call succeeded.
 * @param audit   Receives the audit summary; NULL for a report, audited by its label.
 * @return The text for the model; NULL with a pending error.
 */

typedef char *(*gitlab_api_fn)(void *ctx, GitlabMrClient *client, bool *ok, const char **audit);

/**
 * @brief Runs one GitLab operation through the session's gates and audits it.
 *
 * The offline flag first, then the client, then, for a write, the turn's own
 * restriction and the operator's approval: auto mode approves, safe and ask
 * mode ask once. Only the adapter's sanitized messages reach the text.
 *
 * @param context  Execution context; NULL for the operator command.
 * @param tool     The tool name, for refusals and the audit trail.
 * @param label    What the terminal shows, e.g. "GET projects/:id".
 * @param write    The call changes something on the server.
 * @param run      The operation.
 * @param ctx      Passed to @p run.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *gitlab_run(ToolExecutionContext *context, const char *tool,
				     const char *label, bool write, gitlab_api_fn run, void *ctx)
{
	enum execution_mode mode = session_workspace_execution_mode();
	const char *network = tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_NETWORK);
	const Set *required = write ? Set::of(network, tool_primitives_capability_str(
							 TOOL_PRIMITIVES_CAPABILITY_REMOTE_WRITE), NULL) :
				      Set::of(network, NULL);
	GitlabMrClient *client;
	sp_val *approved = NULL;
	const char *audit = NULL;
	bool ok = false;
	char *text;

	sp_print("%s", "");
	terminal_ui_tool_use("GitLab", label, C_TOOL);

	if (!tool_handlers_network_enabled() ||
	    (mode != EXECUTION_MODE_SAFE &&
	     !Set::has(session_workspace_capability_policy()->for_mode(mode), network)))
		return result_of(sp_fmt("ERROR %s: the session was launched with --no-network. "
					"Nothing here reaches the internet — say so instead of "
					"looking for another route.", tool),
				 TOOL_RESULT_STATUS_DENIED, false);

	client = api_client_override;

	if (!client) {
		if (!api_client_cache)
			api_client_cache = GitlabMrClient::api_from_env(NULL);

		client = api_client_cache;
	}

	if (!client) {
		const char *why;

		if (!sp_err_is(&Exception))
			return NULL;

		why = sp_startswith(sp_err_type()->name, "GitLabMR") ?
			      sp_strdup(sp_err_msg()) : "the GitLab configuration is not usable";
		sp_err_clear();

		return result_of(sp_fmt("ERROR %s: %s", tool, why), TOOL_RESULT_STATUS_DENIED, false);
	}

	if (write) {
		if (context) {
			const char *kind = "", *reason = "";

			if (tool_handlers_turn_restriction(context, &kind, &reason) < 0)
				return NULL;

			/* The investigation gate holds the workspace, not GitLab. */

			if (sp_streq(kind, "role") || sp_streq(kind, "request")) {
				session_workspace_audit_remote_call(tool, sp_fmt("%s refused: %s", label,
										 reason),
								    false, spv_bool(false), required);

				return result_of(sp_fmt("ERROR %s: refused — %s", tool, reason),
						 TOOL_RESULT_STATUS_DENIED, false);
			}
		}

		if (!session_workspace_confirm_remote_write(sp_fmt("GitLab write: %s ?", label))) {
			session_workspace_audit_remote_call(tool, sp_fmt("%s not approved", label),
							    false, spv_bool(false), required);

			return result_of(sp_fmt("CANCELLED %s: the operator did not approve %s", tool,
						label),
					 TOOL_RESULT_STATUS_DENIED, false);
		}

		approved = spv_bool(true);
	}

	text = run(ctx, client, &ok, &audit);

	if (!text) {
		const char *name;

		if (!sp_err_is(&Exception))
			return NULL;

		name = sp_err_type()->name;
		text = sp_startswith(name, "GitLabMR") || sp_streq(name, "ValueError") ?
			       sp_fmt("ERROR %s: %s", tool, sp_err_msg()) :
			       sp_fmt("ERROR %s: the GitLab API call failed (%s)", tool, name);
		sp_err_clear();
		ok = false;
	}

	session_workspace_audit_remote_call(tool, audit ? audit : label, ok, approved, required);
	terminal_ui_tool_result(sp_splitlines(text, false)->items[0], 8);
	sp_print("%s", "");

	return result_of(text, ok ? TOOL_RESULT_STATUS_OK : TOOL_RESULT_STATUS_FAILED, write);
}

/**
 * @brief An integer argument, also given as decimal text.
 *
 * @param args      The arguments.
 * @param key       The key.
 * @param fallback  Returned when it is missing or not an integer.
 * @return The value.
 */

static int64_t int_arg(const sp_val *args, const char *key, int64_t fallback)
{
	const sp_val *value = spv_get(args, key);
	int64_t out;

	if (spv_is_int(value) && !spv_is_bool(value))
		return spv_as_int(value, fallback);

	if (spv_is_str(value) && sp_parse_int(sp_strip(spv_as_str(value)), &out))
		return out;

	return fallback;
}

/**
 * @brief A JSON argument, also given as JSON text.
 *
 * @param args  The arguments.
 * @param key   The key.
 * @param out   Receives the value; NULL when absent.
 * @return 0, or -1 with a pending ValueError when the text is not JSON.
 */

static int json_arg(const sp_val *args, const char *key, sp_val **out)
{
	const sp_val *value = spv_get(args, key);

	*out = NULL;

	if (!value || spv_is_none(value))
		return 0;

	if (spv_is_str(value)) {
		if (sp_empty(sp_strip(spv_as_str(value))))
			return 0;

		*out = sp_json_loads_lax(spv_as_str(value));

		if (sp_err()) {
			sp_err_clear();
			sp_raise(&ValueError, "%s must be a JSON object", key);

			return -1;
		}

		return 0;
	}

	*out = spv_copy(value);

	return 0;
}

/**
 * @brief One REST call as gitlab_run() runs it.
 */

struct api_call {
	const char *method;
	const char *path;
	sp_val *body;
	int64_t max_pages;
};

/**
 * @brief Sends one REST call and renders its reply.
 *
 * @param ctx     The struct api_call.
 * @param client  The client.
 * @param ok      Receives whether it succeeded.
 * @param audit   Receives the audit summary.
 * @return The text; NULL with a pending error.
 */

static char *run_api(void *ctx, GitlabMrClient *client, bool *ok, const char **audit)
{
	struct api_call *call = static_cast<struct api_call *>(ctx);
	GitlabApiReply *reply = gitlab_api_request(client, call->method, call->path, call->body,
						   call->max_pages);

	if (!reply)
		return NULL;

	*ok = reply->ok();
	*audit = reply->audit_summary();

	return reply->render(client, GITLAB_API_OUTPUT_BYTES);
}

/**
 * @brief Handles gitlab_api: one REST call to any path of the GitLab API.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     method, path, body, max_pages.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_gitlab_api(ToolExecutionContext *context,
						       const sp_val *args)
{
	struct api_call call = { 0 };
	const char *method = gitlab_api_method(spv_str_or(spv_get(args, "method"), "GET"));

	if (!method || json_arg(args, "body", &call.body) < 0) {
		char *text;

		if (!sp_err_is(&ValueError))
			return NULL;

		text = sp_fmt("ERROR gitlab_api: %s", sp_err_msg());
		sp_err_clear();

		return result_of(text, TOOL_RESULT_STATUS_FAILED, false);
	}

	call.method = method;
	call.path = spv_str_or(spv_get(args, "path"), "");
	call.max_pages = int_arg(args, "max_pages", 1);

	return gitlab_run(context, "gitlab_api", sp_fmt("%s %s", method, call.path),
			  gitlab_api_method_writes(method), run_api, &call);
}

/**
 * @brief One GraphQL document as gitlab_run() runs it.
 */

struct graphql_call {
	const char *query;
	sp_val *variables;
};

/**
 * @brief Sends one GraphQL document and renders its reply.
 *
 * @param ctx     The struct graphql_call.
 * @param client  The client.
 * @param ok      Receives whether it succeeded.
 * @param audit   Receives the audit summary.
 * @return The text; NULL with a pending error.
 */

static char *run_graphql(void *ctx, GitlabMrClient *client, bool *ok, const char **audit)
{
	struct graphql_call *call = static_cast<struct graphql_call *>(ctx);
	GitlabApiReply *reply = gitlab_api_graphql(client, call->query, call->variables);

	if (!reply)
		return NULL;

	*ok = reply->ok();
	*audit = reply->audit_summary();

	return reply->render(client, GITLAB_API_OUTPUT_BYTES);
}

/**
 * @brief Handles gitlab_graphql: one GraphQL document; a mutation is a write.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     query, variables.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_gitlab_graphql(ToolExecutionContext *context,
							   const sp_val *args)
{
	struct graphql_call call = { 0 };
	bool write;

	call.query = spv_str_or(spv_get(args, "query"), "");

	if (json_arg(args, "variables", &call.variables) < 0) {
		char *text;

		if (!sp_err_is(&ValueError))
			return NULL;

		text = sp_fmt("ERROR gitlab_graphql: %s", sp_err_msg());
		sp_err_clear();

		return result_of(text, TOOL_RESULT_STATUS_FAILED, false);
	}

	write = gitlab_api_graphql_writes(call.query);

	return gitlab_run(context, "gitlab_graphql",
			  write ? "GraphQL mutation" : "GraphQL query", write, run_graphql, &call);
}

/**
 * @brief Builds the pipeline report.
 *
 * @param ctx     The ref, a string.
 * @param client  The client.
 * @param ok      Receives whether it succeeded.
 * @param audit   Unused: the label is the audit summary.
 * @return The text; NULL with a pending error.
 */

static char *run_pipeline(void *ctx, GitlabMrClient *client, bool *ok, const char **audit)
{
	char *text = gitlab_api_pipeline_report(client, static_cast<const char *>(ctx));

	*ok = text != NULL;

	return text;
}

/**
 * @brief Handles gitlab_pipeline_status: the latest pipeline of a ref and its jobs.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     ref, optional.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_pipeline_status(ToolExecutionContext *context,
						const sp_val *args)
{
	const char *ref = sp_strip(spv_str_or(spv_get(args, "ref"), ""));

	return gitlab_run(context, "gitlab_pipeline_status",
			  sp_fmt("pipeline %s", sp_empty(ref) ? "(default branch)" : ref), false,
			  run_pipeline, (void *)ref);
}

/**
 * @brief A job log request as gitlab_run() runs it.
 */

struct log_call {
	int64_t job_id;
	int64_t tail_bytes;
};

/**
 * @brief Builds the job log report.
 *
 * @param ctx     The struct log_call.
 * @param client  The client.
 * @param ok      Receives whether it succeeded.
 * @param audit   Unused: the label is the audit summary.
 * @return The text; NULL with a pending error.
 */

static char *run_log(void *ctx, GitlabMrClient *client, bool *ok, const char **audit)
{
	struct log_call *call = static_cast<struct log_call *>(ctx);
	char *text = gitlab_api_job_log(client, call->job_id, call->tail_bytes);

	*ok = text != NULL;

	return text;
}

/**
 * @brief Handles gitlab_job_log: the cleaned end of one job's log.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     job_id, tail_bytes.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_gitlab_job_log(ToolExecutionContext *context,
							   const sp_val *args)
{
	struct log_call call;

	call.job_id = int_arg(args, "job_id", 0);
	call.tail_bytes = int_arg(args, "tail_bytes", GITLAB_API_LOG_TAIL_BYTES);

	return gitlab_run(context, "gitlab_job_log",
			  sp_fmt("job log %lld", (long long)call.job_id), false, run_log, &call);
}

/**
 * @brief Builds the Pages report.
 *
 * @param ctx     Unused.
 * @param client  The client.
 * @param ok      Receives whether it succeeded.
 * @param audit   Unused: the label is the audit summary.
 * @return The text; NULL with a pending error.
 */

static char *run_pages(void *ctx, GitlabMrClient *client, bool *ok, const char **audit)
{
	char *text = gitlab_api_pages_report(client);

	*ok = text != NULL;

	return text;
}

/**
 * @brief Handles gitlab_pages_status: the project's Pages and its latest pages job.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     None used.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_pages_status(ToolExecutionContext *context,
					     const sp_val *args)
{
	return gitlab_run(context, "gitlab_pages_status", "pages", false, run_pages, NULL);
}
