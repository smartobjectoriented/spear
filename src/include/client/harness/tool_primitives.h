/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Small, dependency-free safety primitives for tool execution.
 *
 * Execution modes, capabilities and the policy that grants them, the canonical
 * tool result, path-policy errors and the shell a complex command runs in.
 * Every other tool-execution module builds on these.
 *
 * A set of capabilities is a Set holding the strings
 * tool_primitives_capability_str() gives ("filesystem:read", "network", ...).
 */

#ifndef HARNESS_TOOL_PRIMITIVES_H
#define HARNESS_TOOL_PRIMITIVES_H

#include <common/sp.h>

class CapabilityPolicy;
class ToolResult;

/**
 * @brief The permission mode a session runs in.
 */

enum execution_mode {
	EXECUTION_MODE_SAFE,
	EXECUTION_MODE_ASK,
	EXECUTION_MODE_AUTO,
};

/**
 * @brief The mode's value: "safe", "ask" or "auto".
 *
 * @param mode  Mode to name.
 * @return A static string.
 */

const char *execution_mode_str(enum execution_mode mode);

/**
 * @brief Reads a mode from its value.
 *
 * @param value  Text to read; NULL matches nothing.
 * @param mode   Receives the mode when the text names one.
 * @return false when the text names no mode, and then *mode is untouched.
 */

bool execution_mode_parse(const char *value, enum execution_mode *mode);

/**
 * @brief What kind of command the policy judged a shell command to be.
 */

enum command_classification {
	COMMAND_CLASSIFICATION_READ_ONLY,
	COMMAND_CLASSIFICATION_WORKSPACE_MUTATING,
	COMMAND_CLASSIFICATION_SHELL_COMPLEX,
	COMMAND_CLASSIFICATION_DANGEROUS,
};

/**
 * @brief The classification's value: "read_only", "workspace_mutating",
 *        "shell_complex" or "dangerous".
 *
 * @param classification  Classification to name.
 * @return A static string.
 */

const char *command_classification_str(enum command_classification classification);

/**
 * @brief Reads a classification from its value.
 *
 * @param value           Text to read; NULL matches nothing.
 * @param classification  Receives the classification when the text names one.
 * @return false when the text names none, and then *classification is untouched.
 */

bool command_classification_parse(const char *value,
				  enum command_classification *classification);

/**
 * @brief One thing a command or a tool may be granted.
 */

enum tool_primitives_capability {
	TOOL_PRIMITIVES_CAPABILITY_FILESYSTEM_READ,

	/**
	 * Read a tree the workspace does not contain. The grant is read-only
	 * by construction: those paths are mounted read-only, so the write
	 * boundary is exactly where it was.
	 */

	TOOL_PRIMITIVES_CAPABILITY_HOST_READ,
	TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE,
	TOOL_PRIMITIVES_CAPABILITY_SHELL_COMPLEX,
	TOOL_PRIMITIVES_CAPABILITY_NETWORK,
	TOOL_PRIMITIVES_CAPABILITY_GPU,
	TOOL_PRIMITIVES_CAPABILITY_SSH,

	/**
	 * Writing to a remote over the network: any git push outside the
	 * narrow git:publish form, a curl POST or similar. Confirmable in
	 * ASK and granted in AUTO, like the network grant it rides on.
	 */

	TOOL_PRIMITIVES_CAPABILITY_REMOTE_WRITE,

	/**
	 * Publishing a branch to the remote the workspace's own `origin`
	 * names. The exact push form the policy validates carries it; every
	 * other write to a remote carries remote:write instead.
	 */

	TOOL_PRIMITIVES_CAPABILITY_GIT_PUBLISH,

	/**
	 * Reading the remote's main with the one exact `git fetch origin main`.
	 * Confirmable in ASK and granted in AUTO; every other fetch keeps the
	 * generic network grant.
	 */

	TOOL_PRIMITIVES_CAPABILITY_GIT_FETCH_VERIFY,

	/**
	 * Merging a merge request through the controller-side GitLab adapter,
	 * against the operator-configured project only. Only the dedicated
	 * tool carries it: no shell command and no remote:write grants a merge.
	 */

	TOOL_PRIMITIVES_CAPABILITY_GITLAB_MERGE,

	/**
	 * Merging a pull request through the controller-side GitHub adapter,
	 * against the operator-configured repository only. Only the dedicated
	 * tool carries it: no shell command and no remote:write grants a merge.
	 */

	TOOL_PRIMITIVES_CAPABILITY_GITHUB_MERGE,
	/** Browser control through the controller's private MCP connection. */
	TOOL_PRIMITIVES_CAPABILITY_BROWSER,
	TOOL_PRIMITIVES_CAPABILITY_CONTAINER_RUNTIME,
	TOOL_PRIMITIVES_CAPABILITY_SECRETS,
};

/**
 * @brief The capability's value.
 *
 * In declaration order: "filesystem:read", "host:read", "workspace:write",
 * "shell:complex", "network", "gpu", "ssh", "remote:write", "git:publish",
 * "git:fetch-verify", "gitlab:merge", "github:merge", "container-runtime",
 * "secrets".
 *
 * @param capability  Capability to name.
 * @return A static string.
 */

const char *tool_primitives_capability_str(enum tool_primitives_capability capability);

/**
 * @brief Reads a capability from its value.
 *
 * @param value       Text to read; NULL matches nothing.
 * @param capability  Receives the capability when the text names one.
 * @return false when the text names none, and then *capability is untouched.
 */

bool tool_primitives_capability_parse(const char *value,
				      enum tool_primitives_capability *capability);

/**
 * @brief How a sandboxed command reaches the network.
 */

enum network_backend {
	NETWORK_BACKEND_CLOSED,
	NETWORK_BACKEND_SLIRP4NETNS,
};

/**
 * @brief The backend's value: "closed" or "slirp4netns".
 *
 * @param backend  Backend to name.
 * @return A static string.
 */

const char *network_backend_str(enum network_backend backend);

/**
 * @brief Reads a network backend from its value.
 *
 * @param value    Text to read; NULL matches nothing.
 * @param backend  Receives the backend when the text names one.
 * @return false when the text names none, and then *backend is untouched.
 */

bool network_backend_parse(const char *value, enum network_backend *backend);

/**
 * @brief Immutable per-mode capability boundary.
 *
 * Each member is a set of capability values. The sets are shared: never
 * modify one, build another policy.
 */

class CapabilityPolicy {
public:
	Set *safe;
	Set *ask;
	Set *auto_; /**< The AUTO mode's set; `auto` is a keyword. */

	/**
	 * @brief Builds a policy from the capabilities each mode grants.
	 *
	 * @param safe   Capability values granted in SAFE; copied, NULL for none.
	 * @param ask    Capability values granted in ASK; copied, NULL for none.
	 * @param auto_  Capability values granted in AUTO; copied, NULL for none.
	 * @return The policy.
	 */

	static CapabilityPolicy *create(const Set *safe, const Set *ask,
						const Set *auto_);

	/**
	 * @brief Gives the capabilities a mode grants.
	 *
	 * @param mode  Mode asked about.
	 * @return The policy's own set for that mode: do not modify it.
	 */

	Set *for_mode(enum execution_mode mode) const;

	/**
	 * @brief The same policy with the network taken out of every mode.
	 *
	 * git:publish, remote:write, git:fetch-verify, gitlab:merge and github:merge
	 * go with the network they work over: a session with no network must not
	 * publish a branch, push a change, verify a remote's main or merge either.
	 *
	 * @return A new policy; @p self is left as it was.
	 */

	CapabilityPolicy *without_network() const;
};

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

const CapabilityPolicy *tool_primitives_default_capability_policy(void);

/**
 * @brief Canonical internal representation of a tool operation result.
 *
 * Immutable once built. The status is one of "ok", "denied", "cancelled",
 * "invalid_path", "not_found", "timeout" and "failed".
 */

class ToolResult {
public:
	const char *status;
	const char *summary;
	const char *stdout;            /**< "" by default. */
	const char *stderr;            /**< "" by default. */
	sp_val *exit_code;             /**< An int, or NULL when nothing exited. */
	Strv *changed_paths; /**< Never NULL; empty by default. */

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

	static ToolResult *create(const char *status, const char *summary);

	/**
	 * @brief Tells whether the operation succeeded.
	 *
	 * @return true when the status is "ok".
	 */

	bool ok() const;

	/**
	 * @brief Renders the string protocol used at the terminal and model boundary.
	 *
	 * "CANCELLED" alone for a cancelled result; otherwise "OK: summary" or
	 * "ERROR: summary", then stdout, stderr and "(exit N)" for a non-zero exit
	 * code, each on its own line when present.
	 *
	 * @return The text.
	 */

	char *to_legacy_text() const;
};

/** @brief A path the workspace policy refuses. Derives from ValueError. */

SP_EXC_DECLARE(PathPolicyError);

/** @brief A path that is allowed but does not exist. Derives from PathPolicyError. */

SP_EXC_DECLARE(PathNotFoundError);

/**
 * @brief Gives the shell a complex command runs in.
 *
 * bash when /bin/bash is executable, because it has `set -o pipefail`: without
 * it `make 2>&1 | tail -20` exits 0 on a failed build. /bin/sh otherwise.
 *
 * @return "/bin/bash" or "/bin/sh", decided once.
 */

const char *tool_primitives_shell_binary(void);

/**
 * @brief Turns pipefail on in a shell that has it, and leaves the others alone.
 *
 * Probed in a subshell first: a non-interactive dash exits on an unsupported
 * `set -o`. Kept on one line so error messages that quote a line number still
 * agree with the command the model wrote.
 */

#define TOOL_PRIMITIVES_PIPEFAIL_PRELUDE \
	"if (set -o pipefail) 2>/dev/null; then set -o pipefail; fi; "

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

char *tool_primitives_decode_command_output(const uint8_t *data, size_t len);

/**
 * @brief Builds the argv that runs a command in a shell, with pipeline failures visible.
 *
 * @param command  Command line as written.
 * @param login    true for a login shell ("-lc"), false for "-c".
 * @return The shell binary, the flag, and the pipefail prelude followed by
 *         the command.
 */

Strv *tool_primitives_shell_argv(const char *command, bool login);

#endif
