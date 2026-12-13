/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Small, dependency-free safety primitives for tool execution: execution
 * modes, capabilities and the policy that grants them, the canonical tool
 * result, path-policy errors and the shell a complex command runs in.
 */

#include <client/harness/tool_primitives.h>

#include <unistd.h>

#include <common/sp.h>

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

/**
 * @brief The mode's value: "safe", "ask" or "auto".
 *
 * @param mode  Mode to name.
 * @return A static string.
 */

const char *execution_mode_str(enum execution_mode mode)
{
	return execution_mode_values[mode];
}

/**
 * @brief Reads a mode from its value.
 *
 * @param value  Text to read; NULL matches nothing.
 * @param mode   Receives the mode when the text names one.
 * @return false when the text names no mode, and then *mode is untouched.
 */

bool execution_mode_parse(const char *value, enum execution_mode *mode)
{
	int index = value_index(execution_mode_values, SP_ARRAY_LEN(execution_mode_values), value);

	if (index < 0)
		return false;

	*mode = (enum execution_mode)index;

	return true;
}

/**
 * @brief The classification's value: "read_only", "workspace_mutating",
 *        "shell_complex" or "dangerous".
 *
 * @param classification  Classification to name.
 * @return A static string.
 */

const char *command_classification_str(enum command_classification classification)
{
	return command_classification_values[classification];
}

/**
 * @brief Reads a classification from its value.
 *
 * @param value           Text to read; NULL matches nothing.
 * @param classification  Receives the classification when the text names one.
 * @return false when the text names none, and then *classification is untouched.
 */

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

/**
 * @brief The capability's value.
 *
 * In declaration order: "filesystem:read", "host:read", "workspace:write",
 * "shell:complex", "network", "gpu", "ssh", "remote:write", "git:publish",
 * "git:fetch-verify", "gitlab:merge", "container-runtime", "secrets".
 *
 * @param capability  Capability to name.
 * @return A static string.
 */

const char *tool_primitives_capability_str(enum tool_primitives_capability capability)
{
	return capability_values[capability];
}

/**
 * @brief Reads a capability from its value.
 *
 * @param value       Text to read; NULL matches nothing.
 * @param capability  Receives the capability when the text names one.
 * @return false when the text names none, and then *capability is untouched.
 */

bool tool_primitives_capability_parse(const char *value,
				      enum tool_primitives_capability *capability)
{
	int index = value_index(capability_values, SP_ARRAY_LEN(capability_values), value);

	if (index < 0)
		return false;

	*capability = (enum tool_primitives_capability)index;

	return true;
}

/**
 * @brief The backend's value: "closed" or "slirp4netns".
 *
 * @param backend  Backend to name.
 * @return A static string.
 */

const char *network_backend_str(enum network_backend backend)
{
	return network_backend_values[backend];
}

/**
 * @brief Reads a network backend from its value.
 *
 * @param value    Text to read; NULL matches nothing.
 * @param backend  Receives the backend when the text names one.
 * @return false when the text names none, and then *backend is untouched.
 */

bool network_backend_parse(const char *value, enum network_backend *backend)
{
	int index = value_index(network_backend_values, SP_ARRAY_LEN(network_backend_values),
				value);

	if (index < 0)
		return false;

	*backend = (enum network_backend)index;

	return true;
}

/**
 * @brief Builds a policy from the capabilities each mode grants.
 *
 * @param safe   Capability values granted in SAFE; copied, NULL for none.
 * @param ask    Capability values granted in ASK; copied, NULL for none.
 * @param auto_  Capability values granted in AUTO; copied, NULL for none.
 * @return The policy.
 */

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

/**
 * @brief Gives the capabilities a mode grants.
 *
 * @param self  Policy.
 * @param mode  Mode asked about.
 * @return The policy's own set for that mode: do not modify it.
 */

struct sp_set *capability_policy_for_mode(const struct capability_policy *self,
					  enum execution_mode mode)
{
	if (mode == EXECUTION_MODE_SAFE)
		return self->safe;

	if (mode == EXECUTION_MODE_ASK)
		return self->ask;

	return self->auto_;
}

/**
 * @brief The same policy with the network taken out of every mode.
 *
 * git:publish, git:fetch-verify and gitlab:merge go with the network they
 * work over: a session with no network must not publish a branch, verify a
 * remote's main or merge either.
 *
 * @param self  Policy.
 * @return A new policy; @p self is left as it was.
 */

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

/**
 * @brief Gives the policy a session starts from.
 *
 * SAFE grants filesystem:read, host:read and shell:complex: what makes SAFE
 * safe is the read-only mount, not the classifier. ASK and AUTO add
 * workspace:write, network, git:publish, git:fetch-verify and gitlab:merge;
 * AUTO is ASK without the prompt, so it never grants less.
 *
 * @return The shared default policy: do not modify it.
 */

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

/**
 * @brief Builds a result with its required fields.
 *
 * The other fields start as: empty stdout and stderr, no exit code, no
 * changed path. Set them directly.
 *
 * @param status   One of the statuses of struct tool_result.
 * @param summary  One-line account of the outcome; NULL reads as "".
 * @return The result.
 */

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

/**
 * @brief Tells whether the operation succeeded.
 *
 * @param self  Result.
 * @return true when the status is "ok".
 */

bool tool_result_ok(const struct tool_result *self)
{
	return sp_streq(self->status, "ok");
}

/**
 * @brief Renders the string protocol used at the terminal and model boundary.
 *
 * "CANCELLED" alone for a cancelled result; otherwise "OK: summary" or
 * "ERROR: summary", then stdout, stderr and "(exit N)" for a non-zero exit
 * code, each on its own line when present.
 *
 * @param self  Result.
 * @return The text.
 */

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

/**
 * @brief Gives the shell a complex command runs in.
 *
 * bash when /bin/bash is executable, because it has `set -o pipefail`: without
 * it `make 2>&1 | tail -20` exits 0 on a failed build. /bin/sh otherwise.
 *
 * @return "/bin/bash" or "/bin/sh", decided once.
 */

const char *tool_primitives_shell_binary(void)
{
	static const char *binary;

	if (!binary)
		binary = access("/bin/bash", X_OK) == 0 ? "/bin/bash" : "/bin/sh";

	return binary;
}

/**
 * @brief Decodes a command's output as the model reads it.
 *
 * UTF-8 with invalid bytes replaced, and line endings exactly as emitted:
 * no carriage return is translated.
 *
 * @param data  Raw bytes; NULL reads as no output.
 * @param len   Number of bytes.
 * @return The text; "" when @p data is NULL.
 */

char *tool_primitives_decode_command_output(const uint8_t *data, size_t len)
{
	if (!data)
		return sp_strdup("");

	return sp_utf8_replace((const char *)data, len);
}

/**
 * @brief Builds the argv that runs a command in a shell, with pipeline failures visible.
 *
 * @param command  Command line as written.
 * @param login    true for a login shell ("-lc"), false for "-c".
 * @return The shell binary, the flag, and the pipefail prelude followed by
 *         the command.
 */

struct sp_strv *tool_primitives_shell_argv(const char *command, bool login)
{
	return sp_strv_of(tool_primitives_shell_binary(), login ? "-lc" : "-c",
			  sp_cat(TOOL_PRIMITIVES_PIPEFAIL_PRELUDE, command, NULL), NULL);
}
