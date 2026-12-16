/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
	"github:merge",
	"browser",
	"container-runtime",
	"secrets",
};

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
 * @brief Builds a policy from the capabilities each mode grants.
 *
 * @param safe   Capability values granted in SAFE; copied, NULL for none.
 * @param ask    Capability values granted in ASK; copied, NULL for none.
 * @param auto_  Capability values granted in AUTO; copied, NULL for none.
 * @return The policy.
 */

CapabilityPolicy *CapabilityPolicy::create(const Set *safe,
						   const Set *ask,
						   const Set *auto_)
{
	CapabilityPolicy *self = SP_NEW(CapabilityPolicy);

	self->safe = safe ? safe->copy() : Set::create();
	self->ask = ask ? ask->copy() : Set::create();
	self->auto_ = auto_ ? auto_->copy() : Set::create();

	return self;
}

/**
 * @brief Gives the capabilities a mode grants.
 *
 * @param mode  Mode asked about.
 * @return The policy's own set for that mode: do not modify it.
 */

Set *CapabilityPolicy::for_mode(enum execution_mode mode) const
{
	if (mode == EXECUTION_MODE_SAFE)
		return this->safe;

	if (mode == EXECUTION_MODE_ASK)
		return this->ask;

	return this->auto_;
}

/**
 * @brief The same policy with the network taken out of every mode.
 *
 * git:publish, remote:write, git:fetch-verify, gitlab:merge and github:merge
 * go with the network they work over: a session with no network must not
 * publish a branch, push a change, verify a remote's main or merge either.
 *
 * @return A new policy; @p self is left as it was.
 */

CapabilityPolicy *CapabilityPolicy::without_network() const
{
	const Set *dropped = Set::of(
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_NETWORK),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_REMOTE_WRITE),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GIT_PUBLISH),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GIT_FETCH_VERIFY),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GITLAB_MERGE),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GITHUB_MERGE),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_BROWSER), NULL);
	CapabilityPolicy *out = SP_NEW(CapabilityPolicy);

	out->safe = this->safe->difference(dropped);
	out->ask = this->ask->difference(dropped);
	out->auto_ = this->auto_->difference(dropped);

	return out;
}

/**
 * @brief Gives the policy a session starts from.
 *
 * SAFE grants filesystem:read, host:read and shell:complex: what makes SAFE
 * safe is the read-only mount, not the classifier. ASK and AUTO add
 * workspace:write, network, remote:write, git:publish, git:fetch-verify,
 * gitlab:merge and github:merge; AUTO is ASK without the prompt, so it never
 * grants less.
 *
 * @return The shared default policy: do not modify it.
 */

const CapabilityPolicy *tool_primitives_default_capability_policy(void)
{
	static const CapabilityPolicy *policy;

	if (!policy) {
		CapabilityPolicy *built = SP_NEW(CapabilityPolicy);

		/*
		 * SAFE grants shell:complex because what makes SAFE safe is the
		 * mount, not the classifier: without workspace:write every root
		 * is mounted read-only, so a pipeline cannot write.
		 */

		built->safe = Set::of("filesystem:read", "host:read", "shell:complex", NULL);
		built->ask = Set::of("filesystem:read", "host:read", "workspace:write",
				       "shell:complex", "network", "remote:write",
				       "git:publish", "git:fetch-verify", "gitlab:merge",
				       "github:merge", "browser", NULL);

		/* AUTO is ASK without the prompt, so it cannot grant less than ASK. */

		built->auto_ = Set::of("filesystem:read", "host:read", "workspace:write",
					 "shell:complex", "network", "remote:write",
					 "git:publish", "git:fetch-verify", "gitlab:merge",
					 "github:merge", "browser", NULL);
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
 * @param status   One of the statuses of ToolResult.
 * @param summary  One-line account of the outcome; NULL reads as "".
 * @return The result.
 */

ToolResult *ToolResult::create(const char *status, const char *summary)
{
	ToolResult *self = SP_NEW(ToolResult);

	self->status = status;
	self->summary = sp_or(summary, "");
	self->stdout = "";
	self->stderr = "";
	self->exit_code = NULL;
	self->changed_paths = Strv::create();

	return self;
}

/**
 * @brief Tells whether the operation succeeded.
 *
 * @return true when the status is "ok".
 */

bool ToolResult::ok() const
{
	return sp_streq(this->status, "ok");
}

/**
 * @brief Renders the string protocol used at the terminal and model boundary.
 *
 * "CANCELLED" alone for a cancelled result; otherwise "OK: summary" or
 * "ERROR: summary", then stdout, stderr and "(exit N)" for a non-zero exit
 * code, each on its own line when present.
 *
 * @return The text.
 */

char *ToolResult::to_legacy_text() const
{
	Strv *pieces = Strv::create();
	const char *prefix;

	if (sp_streq(this->status, "ok"))
		prefix = "OK";
	else if (sp_streq(this->status, "cancelled"))
		return sp_strdup("CANCELLED");
	else
		prefix = "ERROR";

	pieces->push(sp_fmt("%s: %s", prefix, this->summary));

	if (!sp_empty(this->stdout))
		pieces->push(this->stdout);

	if (!sp_empty(this->stderr))
		pieces->push(this->stderr);

	if (this->exit_code && !spv_eq(this->exit_code, spv_int(0)))
		pieces->push(sp_fmt("(exit %s)", spv_to_str(this->exit_code)));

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

Strv *tool_primitives_shell_argv(const char *command, bool login)
{
	return Strv::of(tool_primitives_shell_binary(), login ? "-lc" : "-c",
			  sp_cat(TOOL_PRIMITIVES_PIPEFAIL_PRELUDE, command, NULL), NULL);
}
