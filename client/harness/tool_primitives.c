/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Small, dependency-free safety primitives for tool execution: execution
 * modes, capabilities and the policy that grants them, the canonical tool
 * result, path-policy errors and the shell a complex command runs in.
 */

#include "harness/tool_primitives.h"

#include <unistd.h>

#include "sp.h"

static const char *const execution_mode_values[] = { "safe", "ask", "auto" };

static const char *const command_classification_values[] = {
	"read_only", "workspace_mutating", "shell_complex", "dangerous",
};

static const char *const capability_values[] = {
	"filesystem:read",
	"host:read",
	"workspace:write",
	"shell:complex",
	"network",
	"gpu",
	"ssh",
	"remote:write",
	"git:publish",
	"git:fetch-verify",
	"gitlab:merge",
	"container-runtime",
	"secrets",
};

static const char *const network_backend_values[] = { "closed", "slirp4netns" };

/**
 * @brief Finds a value in a table of enum values.
 *
 * @param values  Table, indexed by the enum.
 * @param count   Number of entries.
 * @param value   Text to find; NULL matches nothing.
 * @return The index, or -1 when the text names no entry.
 */

static int value_index(const char *const *values, size_t count, const char *value)
{
	size_t i;

	for (i = 0; value && i < count; i++) {
		if (strcmp(values[i], value) == 0)
			return (int)i;
	}

	return -1;
}

const char *execution_mode_str(enum execution_mode mode)
{
	return execution_mode_values[mode];
}

bool execution_mode_parse(const char *value, enum execution_mode *mode)
{
	int index = value_index(execution_mode_values, SP_ARRAY_LEN(execution_mode_values), value);

	if (index < 0)
		return false;

	*mode = (enum execution_mode)index;

	return true;
}

const char *command_classification_str(enum command_classification classification)
{
	return command_classification_values[classification];
}

bool command_classification_parse(const char *value,
				  enum command_classification *classification)
{
	int index = value_index(command_classification_values,
				SP_ARRAY_LEN(command_classification_values), value);

	if (index < 0)
		return false;

	*classification = (enum command_classification)index;

	return true;
}

const char *tool_primitives_capability_str(enum tool_primitives_capability capability)
{
	return capability_values[capability];
}

bool tool_primitives_capability_parse(const char *value,
				      enum tool_primitives_capability *capability)
{
	int index = value_index(capability_values, SP_ARRAY_LEN(capability_values), value);

	if (index < 0)
		return false;

	*capability = (enum tool_primitives_capability)index;

	return true;
}

const char *network_backend_str(enum network_backend backend)
{
	return network_backend_values[backend];
}

bool network_backend_parse(const char *value, enum network_backend *backend)
{
	int index = value_index(network_backend_values, SP_ARRAY_LEN(network_backend_values),
				value);

	if (index < 0)
		return false;

	*backend = (enum network_backend)index;

	return true;
}

struct capability_policy *capability_policy_new(const struct sp_set *safe,
						const struct sp_set *ask,
						const struct sp_set *auto_)
{
	struct capability_policy *self = SP_NEW(struct capability_policy);

	self->safe = safe ? sp_set_copy(safe) : sp_set_new();
	self->ask = ask ? sp_set_copy(ask) : sp_set_new();
	self->auto_ = auto_ ? sp_set_copy(auto_) : sp_set_new();

	return self;
}

struct sp_set *capability_policy_for_mode(const struct capability_policy *self,
					  enum execution_mode mode)
{
	if (mode == EXECUTION_MODE_SAFE)
		return self->safe;

	if (mode == EXECUTION_MODE_ASK)
		return self->ask;

	return self->auto_;
}

struct capability_policy *capability_policy_without_network(const struct capability_policy *self)
{
	const struct sp_set *dropped = sp_set_of(
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_NETWORK),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GIT_PUBLISH),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GIT_FETCH_VERIFY),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GITLAB_MERGE), NULL);
	struct capability_policy *out = SP_NEW(struct capability_policy);

	out->safe = sp_set_difference(self->safe, dropped);
	out->ask = sp_set_difference(self->ask, dropped);
	out->auto_ = sp_set_difference(self->auto_, dropped);

	return out;
}

const struct capability_policy *tool_primitives_default_capability_policy(void)
{
	static const struct capability_policy *policy;

	if (!policy) {
		struct capability_policy *built = SP_NEW(struct capability_policy);

		/*
		 * SAFE grants shell:complex because what makes SAFE safe is the
		 * mount, not the classifier: without workspace:write every root
		 * is mounted read-only, so a pipeline cannot write.
		 */

		built->safe = sp_set_of("filesystem:read", "host:read", "shell:complex", NULL);
		built->ask = sp_set_of("filesystem:read", "host:read", "workspace:write",
				       "shell:complex", "network", "git:publish",
				       "git:fetch-verify", "gitlab:merge", NULL);

		/* AUTO is ASK without the prompt, so it cannot grant less than ASK. */

		built->auto_ = sp_set_of("filesystem:read", "host:read", "workspace:write",
					 "shell:complex", "network", "git:publish",
					 "git:fetch-verify", "gitlab:merge", NULL);
		policy = built;
	}

	return policy;
}

struct tool_result *tool_result_new(const char *status, const char *summary)
{
	struct tool_result *self = SP_NEW(struct tool_result);

	self->status = status;
	self->summary = sp_or(summary, "");
	self->stdout = "";
	self->stderr = "";
	self->exit_code = NULL;
	self->changed_paths = sp_strv_new();

	return self;
}

bool tool_result_ok(const struct tool_result *self)
{
	return sp_streq(self->status, "ok");
}

char *tool_result_to_legacy_text(const struct tool_result *self)
{
	struct sp_strv *pieces = sp_strv_new();
	const char *prefix;

	if (sp_streq(self->status, "ok"))
		prefix = "OK";
	else if (sp_streq(self->status, "cancelled"))
		return sp_strdup("CANCELLED");
	else
		prefix = "ERROR";

	sp_strv_push(pieces, sp_fmt("%s: %s", prefix, self->summary));

	if (!sp_empty(self->stdout))
		sp_strv_push(pieces, self->stdout);

	if (!sp_empty(self->stderr))
		sp_strv_push(pieces, self->stderr);

	if (self->exit_code && !spv_eq(self->exit_code, spv_int(0)))
		sp_strv_push(pieces, sp_fmt("(exit %s)", spv_to_str(self->exit_code)));

	return sp_join("\n", pieces);
}

SP_EXC_DEFINE(PathPolicyError, ValueError);
SP_EXC_DEFINE(PathNotFoundError, PathPolicyError);

const char *tool_primitives_shell_binary(void)
{
	static const char *binary;

	if (!binary)
		binary = access("/bin/bash", X_OK) == 0 ? "/bin/bash" : "/bin/sh";

	return binary;
}

char *tool_primitives_decode_command_output(const uint8_t *data, size_t len)
{
	if (!data)
		return sp_strdup("");

	return sp_utf8_replace((const char *)data, len);
}

struct sp_strv *tool_primitives_shell_argv(const char *command, bool login)
{
	return sp_strv_of(tool_primitives_shell_binary(), login ? "-lc" : "-c",
			  sp_cat(TOOL_PRIMITIVES_PIPEFAIL_PRELUDE, command, NULL), NULL);
}
