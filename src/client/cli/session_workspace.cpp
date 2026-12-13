/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The session's workspace: bound project, mode, policy, file primitives.
 *
 * One process runs one session. Its state (the bound project, the directory
 * the tools run in, the execution mode, the command policy and runner) is
 * bound on first use, the current directory standing for the project until
 * the program binds another one.
 */

#include <client/cli/session_workspace.h>

#include <stdio.h>
#include <stdlib.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>
#include <common/sp_term.h>

#include <client/agent/integration/agent_context.h>
#include <client/cli/chat_settings.h>
#include <client/cli/conversation_sessions.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/terminal_ui.h>
#include <client/completion/verdict.h>
#include <client/harness/attach_control.h>
#include <client/harness/checkpoint.h>
#include <client/harness/host_commands.h>
#include <client/harness/provenance.h>
#include <client/harness/safeguards/command_policy.h>
#include <client/harness/safeguards/mutation_boundary.h>
#include <client/harness/safeguards/persistence_check.h>
#include <client/harness/safeguards/target_policy.h>
#include <client/harness/safeguards/write_protection.h>
#include <client/harness/sandbox/resource_control.h>
#include <client/harness/sandbox/sandbox.h>
#include <client/harness/sandbox/tool_runtime.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_router.h>
#include <client/state/tracing.h>
#include <client/task/work_phase.h>

#define C_ACCENT TERMINAL_UI_C_ACCENT
#define C_BOLD TERMINAL_UI_C_BOLD
#define C_DIM TERMINAL_UI_C_DIM
#define C_RST TERMINAL_UI_C_RST

/* The state of the session; see the accessors in the header. */

static struct {
	int init_state; /**< 0 never ran, 1 running or done, -1 failed. */
	sp_val *project_spec;
	const char *project;
	const char *project_root;
	const char *corpus_root;
	const char *project_kind;
	const char *collection_name;
	const char *history_file;
	const char *default_history_file;
	const char *memories_file;
	const char *conversation;
	struct workspace *workspace;
	enum execution_mode execution_mode;
	struct capability_policy *capability_policy;
	bool bypass_permissions;
	struct command_policy *command_policy;
	struct tool_runtime_command_runner *command_runner;
} st;

/**
 * @brief The program's arguments after its name.
 *
 * @return The arguments.
 */

static struct sp_strv *program_args(void)
{
	return sp_strv_slice(sp_app_argv(), 1, SP_END);
}

/**
 * @brief Value of a capability, as the policy sets hold it.
 *
 * @param capability  The capability.
 * @return Its value.
 */

static const char *cap(enum tool_primitives_capability capability)
{
	return tool_primitives_capability_str(capability);
}

/**
 * @brief Then-callback of the start inventory: pins the pristine state.
 *
 * @param ctx  Unused.
 */

static void pin_pristine_then(void *ctx)
{
	attach_control_pin_pristine(NULL);
}

/**
 * @brief The work of session_workspace_init().
 *
 * @return 0, or -1 with a pending error.
 */

static int init_body(void)
{
	const char *name = sp_strip(sp_or(getenv("SPEAR_SESSION"), ""));
	struct tool_runtime_command_runner_opts runner = { 0 };
	struct sp_strv *args;
	char *cwd, *base;
	sp_val *spec;

	st.project_spec = spv_dict();
	st.conversation = conversation_sessions_validate_name(*name ? name : NULL);

	if (sp_err()) {
		char *msg;

		if (!sp_err_is(&ConversationError))
			return -1;

		msg = sp_fmt("--session: %s", sp_err_msg());
		sp_err_clear();
		sp_raise_with(&SystemExit, spv_str(msg), "%s", msg);

		return -1;
	}

	cwd = sp_fs_getcwd();

	if (!cwd)
		return -1;

	base = sp_path_basename(sp_rstrip_chars(cwd, "/"));
	spec = spv_dict_of("name", spv_str(sp_cat("adhoc:", *base ? base : "cwd", NULL)),
			   "path", spv_str(cwd), "kind", spv_str("generic"), NULL);

	if (session_workspace_set_project(spec) < 0)
		return -1;

	args = program_args();
	st.execution_mode = session_workspace_execution_mode_from_argv(args);
	st.capability_policy = session_workspace_capability_policy_from_argv(args);
	st.bypass_permissions = st.execution_mode == EXECUTION_MODE_AUTO;
	st.command_policy = command_policy_new(st.capability_policy, NULL);
	runner.timeout_seconds = 45;
	runner.max_output_chars = 10000;
	runner.sandbox = bubblewrap_sandbox_new(NULL);
	st.command_runner = tool_runtime_command_runner_new(&runner);

	return 0;
}

/**
 * @brief Binds the state of the session, once.
 *
 * Validates SPEAR_SESSION, binds the current directory as an ad hoc project,
 * derives the execution mode and the capability policy from the program's
 * arguments, and creates the command policy and the command runner. Every
 * function of the module calls it on first use; a program calls it at start
 * to fail before anything else runs.
 *
 * @return 0, or -1 with a pending error.
 * @exception SystemExit when SPEAR_SESSION does not name a conversation.
 */

int session_workspace_init(void)
{
	if (st.init_state == 1)
		return 0;

	if (st.init_state == -1)
		return sp_raise(&RuntimeError, "the session could not be bound"), -1;

	st.init_state = 1;

	if (init_body() < 0) {
		st.init_state = -1;

		return -1;
	}

	return 0;
}

/**
 * @brief Binds the session on first use; a failure ends the program.
 *
 * Binding is what loading the module did, so a failure stops everything, as
 * an invalid SPEAR_SESSION must.
 */

static void ensure_init(void)
{
	if (st.init_state == 1)
		return;

	if (session_workspace_init() < 0) {
		if (sp_err_is(&SystemExit))
			fprintf(stderr, "%s\n", sp_err_msg());
		else if (sp_err())
			fprintf(stderr, "%s\n", sp_err_format());

		exit(1);
	}
}

/**
 * @brief Where the sandbox shows the current workspace to a shell command.
 *
 * Asked of the sandbox rather than assumed, so what the prompt tells the
 * model and what a command sees cannot disagree.
 *
 * @return The mount path.
 */

const char *session_workspace_sandbox_mount(void)
{
	ensure_init();

	if (!st.workspace)
		return sandbox_spec_new()->workspace_mount;

	return workspace_effective_mount_root(st.workspace->root, NULL);
}

/**
 * @brief The boundary every filesystem tool path must stay within.
 *
 * @return The workspace; NULL before a project is bound.
 */

struct workspace *session_workspace_workspace(void)
{
	ensure_init();

	return st.workspace;
}

/**
 * @brief Replaces the session's workspace.
 *
 * @param workspace  New workspace; may be NULL.
 */

void session_workspace_set_workspace(struct workspace *workspace)
{
	ensure_init();
	st.workspace = workspace;
}

/**
 * @brief Names the other writable trees and the one way to address them.
 *
 * @return A sentence for the prompt, with its leading space; "" when the
 *         workspace has a single root.
 */

char *session_workspace_extra_roots_note(void)
{
	const char *mount, *neutral = sandbox_spec_new()->workspace_mount;
	struct sp_strv *items = sp_strv_new();
	struct sp_map *mounts;

	ensure_init();

	if (!st.workspace || !st.workspace->extra_roots || !st.workspace->extra_roots->len)
		return sp_strdup("");

	mount = session_workspace_sandbox_mount();
	mounts = workspace_mount_map(st.workspace, mount, !sp_streq(mount, neutral));

	if (!sp_streq(mount, neutral)) {
		for (size_t i = 0; i < st.workspace->extra_roots->len; i++)
			sp_strv_push(items, sp_fmt("`%s`", (const char *)sp_map_get(
							      mounts, st.workspace->extra_roots->items[i])));

		return sp_fmt(" Other declared trees are writable too, at their own paths: "
			      "%s. Those paths work in bash AND in "
			      "edit_file/write_file. Relative paths never reach them.",
			      sp_join(", ", items));
	}

	for (size_t i = 0; i < st.workspace->extra_roots->len; i++) {
		const char *inside = static_cast<const char*>(sp_map_get(mounts, st.workspace->extra_roots->items[i]));
		struct sp_strv *parts = sp_rsplit_n(inside, "/", 1);

		sp_strv_push(items, parts->items[parts->len - 1]);
	}

	sp_strv_sort(items);

	return sp_fmt(" Other declared trees are writable too, each mounted at "
		      "`%ss/<name>`: %s. That path works in bash AND "
		      "in edit_file/write_file — use it, never the host path. Relative "
		      "paths never reach them.", mount, sp_join(", ", items));
}

/**
 * @brief Finds the build tree a directory sits in.
 *
 * A component is not buildable on its own: its build entry points live in the
 * umbrella above it. The tree is recognised by those entry points, not by its
 * name.
 *
 * @param start  Directory to walk up from.
 * @return The tree's root, or NULL when there is none up to the home directory.
 */

const char *session_workspace_enclosing_build_tree(const char *start)
{
	char *current = sp_path_realpath(start);
	char *home = sp_path_expanduser("~");

	for (;;) {
		char *parent;

		if (sp_fs_is_file(sp_path_join(current, "env.sh", NULL)) &&
		    sp_fs_is_file(sp_path_join(current, "scripts", "build.sh", NULL)))
			return current;

		parent = sp_path_dirname(current);

		if (sp_streq(parent, current) || sp_streq(current, home))
			return NULL;

		current = parent;
	}
}

/**
 * @brief The registered corpora, as additional writable roots.
 *
 * @return Their paths, in registry order.
 */

struct sp_strv *session_workspace_corpus_roots(void)
{
	sp_val *projects = corpus_registry_load_projects();
	struct sp_strv *roots = sp_strv_new();
	const char *key;
	sp_val *spec;

	SPV_DICT_FOREACH(projects, key, spec) {
		if (!spv_has(spec, "path"))
			return static_cast<struct sp_strv*>(sp_raise(&KeyError, "'path'"));

		sp_strv_push(roots, spv_to_str(spv_get(spec, "path")));
	}

	(void)key;

	return roots;
}

/**
 * @brief Reads a required key of a project specification.
 *
 * @param spec  The specification.
 * @param key   The key.
 * @return Its value as text; NULL with a pending KeyError when absent.
 */

static const char *spec_key(const sp_val *spec, const char *key)
{
	if (!spv_has(spec, key))
		return static_cast<const char*>(sp_raise(&KeyError, "%s", sp_repr(key)));

	return spv_to_str(spv_get(spec, key));
}

/**
 * @brief Binds everything that depends on the project.
 *
 * Two roots are kept apart: the corpus root is the registered tree the index,
 * the history and the memories belong to, while the tools always run in the
 * current directory, so an edit can never touch another checkout.
 *
 * @param spec  The project, a dict with "name", "path" and "kind", and the
 *              optional keys of a registry entry.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when a required key is missing.
 */

int session_workspace_set_project(const sp_val *spec)
{
	struct sp_strv *args = program_args();
	struct sp_strv *extra = sp_strv_new();
	const char *name, *path, *kind, *tag, *memories;
	sp_val *collection;
	char *cwd;

	/* Kept because an umbrella session's specification is not in the registry. */

	st.project_spec = spv_copy(spec);
	name = spec_key(spec, "name");

	if (!name)
		return -1;

	st.project = name;
	path = spec_key(spec, "path");

	if (!path)
		return -1;

	st.corpus_root = sp_path_realpath(path);
	cwd = sp_fs_getcwd();

	if (!cwd)
		return -1;

	st.project_root = sp_path_realpath(cwd);

	/* The launch directory is the primary root; the registered corpora are extra roots. */

	if (!sp_strv_contains(args, "--single-root")) {
		struct sp_strv *corpora = session_workspace_corpus_roots();
		const char *tree;

		if (!corpora)
			return -1;

		sp_strv_extend(extra, corpora);
		tree = session_workspace_enclosing_build_tree(st.project_root);

		if (tree)
			sp_strv_push(extra, tree);
	}

	st.workspace = workspace_from_path(st.project_root,
					   sp_strv_contains(args, "--allow-absolute-paths"), extra);

	if (!st.workspace)
		return -1;

	if (st.command_policy)
		command_policy_bind_workspace(st.command_policy, st.workspace);

	/* What the trees hold now is what the session did not create. */

	provenance_capture(workspace_roots(st.workspace), true, pin_pristine_then, NULL);
	kind = spec_key(spec, "kind");

	if (!kind)
		return -1;

	st.project_kind = kind;

	/* Corpus identity is keyed by the corpus root, so subdirectories share it. */

	tag = sp_cpslice(sp_md5_hex(st.corpus_root), 0, 8);
	collection = spv_get(spec, "collection");
	st.collection_name = spv_truthy(collection) ? spv_to_str(collection)
						    : sp_fmt("adhoc_%s", tag);
	st.default_history_file = sp_fmt("%s/history-adhoc-%s.json", chat_settings_state_dir(),
					 tag);
	st.history_file = conversation_sessions_history_file(st.default_history_file,
							     st.conversation);

	if (!st.history_file)
		return -1;

	st.memories_file = sp_fmt("%s/memories-adhoc-%s.md", chat_settings_state_dir(), tag);
	memories = getenv("SPEAR_MEMORIES_FILE");

	if (!sp_empty(memories))
		st.memories_file = sp_strdup(memories);

	return 0;
}

/**
 * @brief The specification the bound project was resolved to.
 *
 * Kept because it is not always in the registry: an umbrella session is
 * synthesised from what sits under the current directory.
 *
 * @return A dict; empty before a project is bound.
 */

sp_val *session_workspace_project_spec(void)
{
	ensure_init();

	return st.project_spec;
}

/**
 * @brief Replaces the bound project's specification.
 *
 * @param spec  New specification, a dict.
 */

void session_workspace_set_project_spec(sp_val *spec)
{
	ensure_init();
	st.project_spec = spec;
}

/**
 * @brief Name of the bound project.
 *
 * @return The name.
 */

const char *session_workspace_project(void)
{
	ensure_init();

	return st.project;
}

/**
 * @brief Replaces the name of the bound project, and nothing derived from it.
 *
 * @param name  New name.
 */

void session_workspace_set_project_name(const char *name)
{
	ensure_init();
	st.project = name;
}

/**
 * @brief Where the tools run: the directory the session was launched in.
 *
 * @return Its real path.
 */

const char *session_workspace_project_root(void)
{
	ensure_init();

	return st.project_root;
}

/**
 * @brief Replaces the directory the tools run in.
 *
 * @param path  New root.
 */

void session_workspace_set_project_root(const char *path)
{
	ensure_init();
	st.project_root = path;
}

/**
 * @brief The registered tree the index, the history and the memories belong to.
 *
 * @return Its real path.
 */

const char *session_workspace_corpus_root(void)
{
	ensure_init();

	return st.corpus_root;
}

/**
 * @brief Kind of the bound project, as its specification states it.
 *
 * @return The kind.
 */

const char *session_workspace_project_kind(void)
{
	ensure_init();

	return st.project_kind;
}

/**
 * @brief Name of the retrieval collection of the bound corpus.
 *
 * @return The name the specification gives, else one derived from the corpus root.
 */

const char *session_workspace_collection_name(void)
{
	ensure_init();

	return st.collection_name;
}

/**
 * @brief File the current conversation keeps its history in.
 *
 * @return Its path.
 */

const char *session_workspace_history_file(void)
{
	ensure_init();

	return st.history_file;
}

/**
 * @brief Replaces the history file, when the session changes conversation.
 *
 * @param path  New path.
 */

void session_workspace_set_history_file(const char *path)
{
	ensure_init();
	st.history_file = path;
}

/**
 * @brief History file of the corpus's default conversation.
 *
 * @return Its path.
 */

const char *session_workspace_default_history_file(void)
{
	ensure_init();

	return st.default_history_file;
}

/**
 * @brief File the bound corpus keeps its memories in.
 *
 * @return Its path; the one SPEAR_MEMORIES_FILE names when it is set.
 */

const char *session_workspace_memories_file(void)
{
	ensure_init();

	return st.memories_file;
}

/**
 * @brief Replaces the memories file.
 *
 * @param path  New path.
 */

void session_workspace_set_memories_file(const char *path)
{
	ensure_init();
	st.memories_file = path;
}

/**
 * @brief The conversation this process holds.
 *
 * @return Its name; NULL for the corpus's default one.
 */

const char *session_workspace_conversation(void)
{
	ensure_init();

	return st.conversation;
}

/**
 * @brief Replaces the conversation this process holds.
 *
 * @param name  New name; NULL for the default one.
 */

void session_workspace_set_conversation(const char *name)
{
	ensure_init();
	st.conversation = name;
}

/**
 * @brief Maps the permission flags onto the execution modes.
 *
 * The last flag wins; safe without any.
 *
 * @param argv  Program arguments.
 * @return The mode.
 */

enum execution_mode session_workspace_execution_mode_from_argv(const struct sp_strv *argv)
{
	enum execution_mode mode = EXECUTION_MODE_SAFE;

	for (size_t i = 0; argv && i < argv->len; i++) {
		const char *arg = argv->items[i];

		if (sp_streq(arg, "--safe"))
			mode = EXECUTION_MODE_SAFE;
		else if (sp_streq(arg, "--ask") || sp_streq(arg, "--confirm") ||
			 sp_streq(arg, "--no-bypass"))
			mode = EXECUTION_MODE_ASK;
		else if (sp_streq(arg, "--auto") || sp_streq(arg, "--bypass-permissions") ||
			 sp_streq(arg, "--yolo") || sp_streq(arg, "-y"))
			mode = EXECUTION_MODE_AUTO;
	}

	return mode;
}

/**
 * @brief Applies the capability restriction flag, `--no-network`.
 *
 * @param argv  Program arguments.
 * @return The default capability policy, without the network when asked.
 */

struct capability_policy *session_workspace_capability_policy_from_argv(const struct sp_strv *argv)
{
	struct capability_policy *policy =
		(struct capability_policy *)tool_primitives_default_capability_policy();

	if (argv && sp_strv_contains(argv, "--no-network"))
		policy = capability_policy_without_network(policy);

	return policy;
}

/**
 * @brief Execution mode of the session.
 *
 * @return The mode.
 */

enum execution_mode session_workspace_execution_mode(void)
{
	ensure_init();

	return st.execution_mode;
}

/**
 * @brief Replaces the execution mode of the session.
 *
 * @param mode  New mode.
 */

void session_workspace_set_execution_mode(enum execution_mode mode)
{
	ensure_init();
	st.execution_mode = mode;
}

/**
 * @brief Capability policy of the session.
 *
 * @return The policy.
 */

struct capability_policy *session_workspace_capability_policy(void)
{
	ensure_init();

	return st.capability_policy;
}

/**
 * @brief Whether the session was launched in auto mode.
 *
 * A display flag only: decisions read the execution mode.
 *
 * @return True when it was.
 */

bool session_workspace_bypass_permissions(void)
{
	ensure_init();

	return st.bypass_permissions;
}

/**
 * @brief A tool path without its surrounding blanks and quotes.
 *
 * @param path  Path as received.
 * @return The cleaned path.
 */

static char *clean_path(const char *path)
{
	return sp_strip_chars(sp_strip(sp_or(path, "")), "'\"");
}

/**
 * @brief Resolves a filesystem tool path inside the workspace.
 *
 * @param path  Path as the tool received it; surrounding blanks and quotes are dropped.
 * @return The resolved path; NULL with a pending error.
 * @exception PathPolicyError when the path leaves the workspace.
 */

const char *session_workspace_resolve_path(const char *path)
{
	ensure_init();

	return workspace_resolve(st.workspace, clean_path(path), false);
}

/**
 * @brief Vets a read beyond the declared trees.
 *
 * Such a read happens on this side of the sandbox, where no mask hides a
 * credential, so a directory holding one is refused whole.
 *
 * @param path  Path as the tool received it.
 * @return The path the read reaches; NULL when the path is not absolute, or
 *         with a pending error.
 * @exception PathPolicyError when the read is refused.
 */

const char *session_workspace_outside_read(const char *path)
{
	const char *value, *refusal = "";
	struct sp_strv *secrets;
	char *literal, *prefix;

	ensure_init();
	value = sp_path_expanduser(clean_path(path));

	if (!sp_startswith(value, "/"))
		return NULL;

	literal = sp_path_normpath(value);
	command_policy_outside_read_target(st.command_policy, literal, &refusal);

	if (sp_err())
		return NULL;

	if (!sp_empty(refusal))
		return static_cast<const char*>(sp_raise(&PathPolicyError, "%s", refusal));

	secrets = command_policy_credential_paths();
	prefix = sp_cat(sp_rstrip_chars(literal, "/"), "/", NULL);

	for (size_t i = 0; secrets && i < secrets->len; i++)
		if (sp_startswith(secrets->items[i], prefix))
			return static_cast<const char*>(sp_raise(&PathPolicyError,
					"%s holds credentials: name the file you need under it, or "
					"search it with grep in the terminal, where they are masked.",
					literal));

	return literal;
}

/**
 * @brief Asks the operator to approve an action, as the execution mode allows.
 *
 * Auto mode accepts and says so, safe mode refuses without asking. The answer
 * typed is kept out of the input history.
 *
 * @param prompt  The question.
 * @return True when approved.
 */

bool session_workspace_confirm(const char *prompt)
{
	const char *last;
	char *answer;
	int64_t n;

	ensure_init();

	if (st.execution_mode == EXECUTION_MODE_AUTO) {
		printf("  %s " C_DIM "— auto-accepted (bypass permissions)" C_RST "\n", prompt);

		return true;
	}

	if (st.execution_mode == EXECUTION_MODE_SAFE)
		return false;

	printf("  %s\n", prompt);
	printf("  " C_ACCENT "❯" C_RST " 1. Yes " C_DIM "(Enter)" C_RST "\n");
	printf("    2. No\n");
	answer = sp_term_input("  ");

	if (!answer) {
		sp_err_clear();
		printf("\n");

		return false;
	}

	answer = sp_lower(sp_strip(answer));

	/* Keep confirmation answers out of the arrow-key input history. */

	n = sp_term_history_length();
	last = n > 0 ? sp_term_history_item(n) : NULL;

	if (*answer && n > 0 && sp_streq(sp_lower(sp_strip(sp_or(last, ""))), answer) &&
	    sp_term_history_remove(n - 1) < 0)
		sp_err_clear();

	return sp_streq(answer, "") || sp_streq(answer, "1") || sp_streq(answer, "o") ||
	       sp_streq(answer, "oui") || sp_streq(answer, "y") || sp_streq(answer, "yes");
}

/**
 * @brief Approval callback the policies call in ask mode.
 *
 * @param ctx     Unused.
 * @param prompt  The question.
 * @return The operator's answer.
 */

static bool approve_cb(void *ctx, const char *prompt)
{
	return session_workspace_confirm(prompt);
}

/**
 * @brief The categorical refusal of safe mode, before any check on the content.
 *
 * In safe mode no approval is coming, so a refusal about the content would
 * answer a question nobody can reach.
 *
 * @param action  Name of the action, as the refusal words it.
 * @return The refusal; NULL when the mode permits mutation at all.
 */

char *session_workspace_safe_mode_refusal(const char *action)
{
	ensure_init();

	if (st.execution_mode != EXECUTION_MODE_SAFE)
		return NULL;

	return sp_fmt("ERROR: %s is refused -- this session runs in safe mode, "
		      "where nothing is written. No other tool or command can write "
		      "either. Say what the change would be, in full, and stop there.", action);
}

/**
 * @brief Tells whether this turn may change the tree at all.
 *
 * Asked before anything is proposed: a turn told not to modify anything, or a
 * session in safe mode, must not turn model output into a mutation attempt.
 *
 * @param agent_context  Context of the turn; may be NULL.
 * @return False for a read-only turn and in safe mode.
 */

bool session_workspace_mutation_permitted(const struct agent_context *agent_context)
{
	ensure_init();

	if (agent_context && agent_context->read_only)
		return false;

	return st.execution_mode != EXECUTION_MODE_SAFE;
}

/**
 * @brief Warns that an audit record could not be written, and carries on.
 *
 * The callers have no way to report an error: the action goes ahead, but
 * the operator must know the audit trail now misses it.
 *
 * @param action  Action whose record was lost.
 */

static void audit_lost(const char *action)
{
	fprintf(stderr, "%swarning: the audit record of %s could not be written: %s%s\n",
		TERMINAL_UI_C_WARN, action, sp_err_msg(), TERMINAL_UI_C_RST);
	sp_err_clear();
}

/**
 * @brief Writes one record of the mutation trail.
 *
 * A trail that cannot be written leaves its error pending for the caller.
 *
 * @param action    Name of the action.
 * @param mode      Execution mode in force.
 * @param approved  Bool, or NULL when no approval was asked.
 * @param result    Outcome of the attempt.
 * @param opts      Further metadata; NULL for none.
 * @return 0, or -1 with a pending error.
 */

static int audit(const char *action, enum execution_mode mode, sp_val *approved,
		 const struct tool_result *result,
		 const struct audit_logger_record_mutation_opts *opts)
{
	return audit_logger_record_mutation(chat_settings_audit_logger(), action, mode,
					    st.workspace, approved, result, opts);
}

/**
 * @brief Authorises a mutation and audits every rejected or cancelled attempt.
 *
 * @param prompt   The question put to the operator in ask mode.
 * @param action   Name of the action, for the audit trail.
 * @param paths    Paths it would change; may be NULL.
 * @param command  Command it would run, or NULL.
 * @return The refusal; NULL when the mutation may proceed.
 */

struct tool_result *session_workspace_authorize_mutation(const char *prompt, const char *action,
							 const struct sp_strv *paths,
							 const char *command)
{
	struct audit_logger_record_mutation_opts opts = { 0 };
	struct tool_result *result;

	ensure_init();
	result = tool_policy_authorize_mutation(tool_policy_new(st.execution_mode, approve_cb, NULL),
						prompt);

	if (result) {
		bool refused = sp_streq(result->status, "denied") ||
			       sp_streq(result->status, "cancelled");

		opts.paths = paths;
		opts.command = command;

		if (audit(action, st.execution_mode, refused ? spv_bool(false) : NULL, result,
			  &opts) < 0)
			audit_lost(action);
	}

	return result;
}

/**
 * @brief Records the outcome of an authorised mutation attempt, metadata only.
 *
 * @param action       Name of the action.
 * @param result_text  What the tool answered; its prefix gives the status.
 * @param paths        Paths concerned; may be NULL.
 * @param command      Command concerned, or NULL.
 */

void session_workspace_audit_mutation_result(const char *action, const char *result_text,
					     const struct sp_strv *paths, const char *command)
{
	struct audit_logger_record_mutation_opts opts = { 0 };
	struct tool_result *result;

	ensure_init();

	if (sp_startswith(result_text, "OK:"))
		result = tool_result_new("ok", sp_strip(result_text + 3));
	else if (sp_startswith(result_text, "CANCELLED"))
		result = tool_result_new("cancelled", result_text);
	else
		result = tool_result_new("failed", sp_cpslice(result_text, 0, 500));

	opts.paths = paths;
	opts.command = command;

	if (audit(action, st.execution_mode, spv_bool(true), result, &opts) < 0)
		audit_lost(action);
}

/**
 * @brief Records a mutation rejected before authorisation, such as a bad path.
 *
 * @param action   Name of the action.
 * @param summary  Why; cut to 500 characters.
 * @param paths    Paths concerned; may be NULL.
 */

void session_workspace_audit_rejected_mutation(const char *action, const char *summary,
					       const struct sp_strv *paths)
{
	struct audit_logger_record_mutation_opts opts = { 0 };

	ensure_init();
	opts.paths = paths;

	if (audit(action, st.execution_mode, spv_bool(false),
		  tool_result_new("invalid_path", sp_cpslice(summary, 0, 500)), &opts) < 0)
		audit_lost(action);
}

/**
 * @brief Router refusals that are mutation denials and belong in the mutation trail.
 *
 * Named rather than inferred from the status: a denied envelope may be a role
 * refusal or a repeat suppression, which are not mutations.
 *
 * @return The error categories.
 */

const struct sp_set *session_workspace_router_mutation_denials(void)
{
	static struct sp_set *denials;

	if (!denials)
		denials = sp_set_of("read_only_task", "execution_mode_denied",
				    "outside_requested_scope", WORK_PHASE_NO_AUTHORITY,
				    WORK_PHASE_NO_IMPLEMENTATION, WORK_PHASE_NO_PLAN,
				    WORK_PHASE_REVIEW_IS_READ_ONLY, NULL);

	return denials;
}

/**
 * @brief What the operator is told when the router refuses a call, by category.
 *
 * Each line says what happened and stops: a refusal is not a menu.
 *
 * @param category  The category the router stamped on its answer; may be NULL.
 * @return The phrase, `{mode}` standing for the execution mode; NULL for
 *         a category that is not the router's own.
 */

static const char *router_refusal_notice(const char *category)
{
	static const char *const table[][2] = {
		{ "read_only_task", "the task is read-only" },
		{ "outside_requested_scope", "outside the target the request named" },
		{ "outside_project", "outside this project" },
		{ WORK_PHASE_NO_AUTHORITY, "the authoritative source has not been read yet" },
		{ WORK_PHASE_NO_IMPLEMENTATION, "the implementation has not been read yet" },
		{ WORK_PHASE_NO_PLAN, "no evidence-backed plan has been recorded yet" },
		{ WORK_PHASE_REVIEW_IS_READ_ONLY, "the normative review is read-only" },
		{ "execution_mode_denied", "unavailable in {mode} mode" },
		{ "permission_denied", "not available to this role" },
		{ "failed_action_repeated", "this call already failed this turn" },
		{ "cached_action_repeated", "this call was already answered this turn" },
		{ "interrupted", "interrupted before it ran" },
	};

	for (size_t i = 0; category && i < SP_ARRAY_LEN(table); i++)
		if (sp_streq(table[i][0], category))
			return table[i][1];

	return NULL;
}

/**
 * @brief Prints one line for a call the router refused before any handler saw it.
 *
 * Such a refusal happens before dispatch, so nothing else shows it to the
 * operator.
 *
 * @param name      Name of the tool.
 * @param envelope  The router's answer.
 * @return True when something was printed.
 */

bool session_workspace_announce_router_refusal(const char *name,
					       const struct tool_result_envelope *envelope)
{
	const char *phrase = router_refusal_notice(envelope ? envelope->error_category : NULL);

	ensure_init();

	if (!phrase)
		return false;

	terminal_ui_tool_result(sp_fmt("%s refused: %s", name,
				       sp_replace(phrase, "{mode}",
						  execution_mode_str(st.execution_mode))),
				TERMINAL_UI_TOOL_RESULT_MAX_LINES);

	return true;
}

/**
 * @brief Records a mutation the policy refused before it was ever proposed.
 *
 * Kept apart from a malformed request: the two call for different responses
 * from whoever reads the trail.
 *
 * @param action   Name of the action.
 * @param summary  Why; cut to 500 characters.
 * @param paths    Paths concerned; may be NULL.
 */

void session_workspace_audit_denied_mutation(const char *action, const char *summary,
					     const struct sp_strv *paths)
{
	struct audit_logger_record_mutation_opts opts = { 0 };

	ensure_init();
	opts.paths = paths;

	if (audit(action, st.execution_mode, spv_bool(false),
		  tool_result_new("denied", sp_cpslice(summary, 0, 500)), &opts) < 0)
		audit_lost(action);
}

/** State of the walk of session_workspace_find_file(). */

struct find_walk {
	const char *basename;
	struct sp_strv *candidates;
};

/**
 * @brief Visits one directory of the walk: prunes it, collects a candidate.
 *
 * @param ctx    The walk's state.
 * @param entry  The directory.
 * @return 0, or -1 with a pending error.
 */

static int find_visit(void *ctx, struct sp_walk_entry *entry)
{
	struct find_walk *walk = static_cast<struct find_walk*>(ctx);
	struct sp_strv *kept = sp_strv_new();
	char *relative, *resolved;

	for (size_t i = 0; i < entry->dirnames->len; i++)
		if (!sp_streq(entry->dirnames->items[i], ".git") &&
		    !sp_streq(entry->dirnames->items[i], "tmp"))
			sp_strv_push(kept, entry->dirnames->items[i]);

	sp_strv_clear(entry->dirnames);
	sp_strv_extend(entry->dirnames, kept);

	if (!sp_strv_contains(entry->filenames, walk->basename))
		return 0;

	/* The resolver takes a workspace-relative path; it stays the containment authority. */

	relative = sp_path_relative_to(sp_path_join(entry->dirpath, walk->basename, NULL),
				       st.workspace->root);

	if (!relative) {
		if (!sp_err_is(&ValueError))
			return -1;

		sp_err_clear();

		return 0;
	}

	resolved = workspace_resolve(st.workspace, relative, false);

	if (!resolved) {
		if (!sp_err_is(&PathPolicyError))
			return -1;

		sp_err_clear();

		return 0;
	}

	sp_strv_push(walk->candidates, resolved);

	return 0;
}

/**
 * @brief Resolves a file name or a partial path to a file of the workspace.
 *
 * Falls back to a walk of the primary root, where the candidate whose path
 * contains the name wins.
 *
 * @param name  Name or partial path.
 * @return The file's path; NULL when there is none.
 */

const char *session_workspace_find_file(const char *name)
{
	struct find_walk walk;
	const char *fpath;
	char *needle;

	ensure_init();
	fpath = session_workspace_resolve_path(name);

	if (!fpath) {
		if (sp_err_is(&PathPolicyError))
			sp_err_clear();

		return NULL;
	}

	if (sp_fs_is_file(fpath))
		return fpath;

	walk.basename = sp_path_basename(sp_rstrip_chars(sp_or(name, ""), "/"));
	walk.candidates = sp_strv_new();

	if (sp_fs_walk_each(st.workspace->root, false, find_visit, &walk) < 0)
		return NULL;

	if (walk.candidates->len == 1)
		return walk.candidates->items[0];

	if (walk.candidates->len > 1) {
		needle = sp_replace(name, "/", "");

		for (size_t i = 0; i < walk.candidates->len; i++) {
			char *rel = sp_path_relative_to(walk.candidates->items[i],
							st.workspace->root);

			if (rel && sp_contains(sp_replace(rel, "/", ""), needle))
				return walk.candidates->items[i];

			sp_err_clear();
		}

		return walk.candidates->items[0];
	}

	return NULL;
}

/**
 * @brief Reads a file of the workspace for the model.
 *
 * @param path  Name or partial path.
 * @return The content under a header naming the file, truncated past 15000
 *         characters, or a text starting with "ERROR:"; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

char *session_workspace_read_file(const char *path)
{
	const char *fpath;
	char *relpath, *content;
	size_t len;

	ensure_init();

	if (!session_workspace_resolve_path(path)) {
		char *msg;

		if (!sp_err_is(&PathPolicyError))
			return NULL;

		msg = sp_strdup(sp_err_msg());
		sp_err_clear();
		session_workspace_audit_rejected_mutation("edit_file", msg,
							  sp_strv_of(path, NULL));

		return sp_fmt("ERROR: %s", msg);
	}

	fpath = session_workspace_find_file(path);

	if (!fpath) {
		if (sp_err())
			return NULL;

		return sp_fmt("ERROR: file not found: %s", path);
	}

	relpath = sp_path_relpath(fpath, st.project_root);
	content = sp_fs_read_text_ex(fpath, SP_DECODE_REPLACE, false);

	if (!content)
		return NULL;

	len = sp_cplen(content);

	if (len > 15000)
		content = sp_fmt("%s\n... (truncated, %zu chars total)",
				 sp_cpslice(content, 0, 15000), len);

	return sp_fmt("[file: %s]\n%s", relpath, content);
}

/**
 * @brief The compiled pattern of a pattern string, kept.
 *
 * @param slot     Where it is kept.
 * @param pattern  Its source.
 * @param flags    Its flags.
 * @return The pattern.
 */

static struct sp_re *compiled(struct sp_re **slot, const char *pattern, int flags)
{
	if (!*slot)
		*slot = sp_re_compile(pattern, flags);

	return *slot;
}

/**
 * @brief The exports a carried-over session could make that steer git while it writes.
 *
 * @return The pattern.
 */

static struct sp_re *steering_export_re(void)
{
	static struct sp_re *re;

	return compiled(&re, "^(?:GIT_(?!PAGER$)\\w+|XDG_\\w+|LD_\\w+|BASH_ENV|ENV|EDITOR|VISUAL)$",
			0);
}

/**
 * @brief The variables a terminal session script restores before its command.
 *
 * @param script  The script; may be NULL.
 * @return Name to value (const char *).
 */

static struct sp_map *session_exports(const char *script)
{
	static struct sp_re *declare, *unescape;
	struct sp_strv *lines = sp_splitlines(sp_or(script, ""), false);
	struct sp_map *found = sp_map_new();

	for (size_t i = 0; i < lines->len; i++) {
		struct sp_match *m = sp_re_match(
			compiled(&declare, "declare -x ([A-Za-z_]\\w*)(?:=\"((?:[^\"\\\\]|\\\\.)*)\")?$",
				 0),
			lines->items[i]);

		if (m)
			sp_map_set(found, sp_match_group(m, 1),
				   sp_re_sub(compiled(&unescape, "\\\\(.)", 0), "\\1",
					     sp_or(sp_match_group(m, 2), ""), 0));
	}

	return found;
}

/**
 * @brief Translates a path as the sandbox names it to the host's.
 *
 * @param aliases  Path inside the sandbox to host path (const char *).
 * @param path     The path; NULL gives NULL.
 * @return The host path.
 */

static const char *host_path(const struct sp_map *aliases, const char *path)
{
	const char *inside;
	void *outside;

	if (!path)
		return NULL;

	SP_MAP_FOREACH(aliases, inside, outside) {
		if (sp_streq(path, inside) ||
		    sp_startswith(path, sp_cat(sp_rstrip_chars(inside, "/"), "/", NULL)))
			return sp_cat((const char *)outside, path + strlen(inside), NULL);
	}

	return path;
}

/**
 * @brief Whether the session around a command makes its git something else.
 *
 * An export that redirects git or loads code into it, a HOME other than the
 * sandbox's, or a writable directory ahead of the system's git on PATH that
 * holds a `git`, or could by the time a second git command runs.
 *
 * @param cmd      The command.
 * @param script   The session script it runs in; may be NULL.
 * @param aliases  Path inside the sandbox to host path.
 * @return True when git is steered.
 */

static bool git_is_steered(const char *cmd, const char *script, const struct sp_map *aliases)
{
	struct sandbox_spec *spec = sandbox_spec_new();
	struct sp_map *exports = session_exports(script);
	struct sp_strv *writable = workspace_roots(st.workspace);
	struct sp_vec *stages;
	struct sp_strv *entries;
	const char *name, *home, *path;
	void *value;
	int64_t gits = 0;
	bool several;

	SP_MAP_FOREACH(exports, name, value) {
		if (sp_re_match(steering_export_re(), name))
			return true;
	}

	home = static_cast<const char*>(sp_map_has(exports, "HOME") ? sp_map_get(exports, "HOME") : spec->home);

	if (!sp_streq(home, spec->home))
		return true;

	sp_strv_push(writable, spec->home);

	SP_MAP_FOREACH(aliases, name, value) {
		sp_strv_push(writable, static_cast<const char*>(value));
	}

	stages = command_policy_stage_argvs(st.command_policy, cmd, 0);

	for (size_t i = 0; stages && i < stages->len; i++)
		if (sp_streq(((struct sp_strv *)stages->items[i])->items[0], "git"))
			gits++;

	several = gits > 1;
	path = static_cast<const char*>(sp_map_has(exports, "PATH") ? sp_map_get(exports, "PATH") : spec->path);
	entries = sp_split(path, ":");

	for (size_t i = 0; i < entries->len; i++) {
		const char *entry = entries->items[i];
		const char *host;

		if (sp_streq(entry, "/usr/bin") || sp_streq(entry, "/bin"))
			return false;

		if (!sp_startswith(entry, "/"))
			return true;

		host = host_path(aliases, entry);

		if (!sp_empty(write_protection_within(sp_path_realpath(host), writable)) &&
		    (several || sp_fs_lexists(sp_path_join(host, "git", NULL))))
			return true;
	}

	return false;
}

/**
 * @brief Mount path to host path, for every root bound away from its own path.
 *
 * @return The aliases (const char *).
 */

static struct sp_map *host_aliases(void)
{
	const char *mount = workspace_effective_mount_root(st.workspace->root, NULL);
	struct sp_map *map = workspace_mount_map(st.workspace, mount,
						 !sp_streq(mount, sandbox_spec_new()->workspace_mount));
	struct sp_map *aliases = sp_map_new();
	const char *host;
	void *inside;

	SP_MAP_FOREACH(map, host, inside) {
		if (!sp_streq(static_cast<const char*>(inside), host))
			sp_map_set(aliases, static_cast<const char*>(inside), (void *)host);
	}

	return aliases;
}

/**
 * @brief The pattern of a word the shell would expand, which cannot be read here.
 *
 * @return The pattern.
 */

static struct sp_re *unread_word_re(void)
{
	static struct sp_re *re;

	return compiled(&re, "[$`*?\\[\\]{}~]", 0);
}

/** One stage of a command with the directory it runs in. */

struct stage_where {
	const char *directory; /**< NULL once a `cd` names a place that cannot be read. */
	struct sp_strv *argv;
};

/**
 * @brief The stages of a command with their directories, its `cd`s followed.
 *
 * @param cmd      The command.
 * @param cwd      Where it starts.
 * @param aliases  Path inside the sandbox to host path.
 * @return The stages (struct stage_where *).
 */

static struct sp_vec *stages_where(const char *cmd, const char *cwd, const struct sp_map *aliases)
{
	struct sp_vec *stages = command_policy_stage_argvs(st.command_policy, cmd, 0);
	struct sp_vec *out = sp_vec_new();
	const char *directory = host_path(aliases, cwd);

	for (size_t i = 0; stages && i < stages->len; i++) {
		struct sp_strv *argv = static_cast<struct sp_strv*>(stages->items[i]);
		struct stage_where *where;

		if (sp_streq(argv->items[0], "cd")) {
			struct sp_strv *operands = sp_strv_new();

			for (size_t k = 1; k < argv->len; k++)
				if (!sp_streq(argv->items[k], "-P") && !sp_streq(argv->items[k], "-L") &&
				    !sp_streq(argv->items[k], "--"))
					sp_strv_push(operands, argv->items[k]);

			if (!directory || operands->len != 1 ||
			    sp_re_search(unread_word_re(), operands->items[0]))
				directory = NULL;
			else
				directory = sp_path_normpath(sp_path_join(
					directory, host_path(aliases, operands->items[0]), NULL));

			continue;
		}

		where = SP_NEW(struct stage_where);
		where->directory = directory;
		where->argv = argv;
		sp_vec_push(out, where);
	}

	return out;
}

/**
 * @brief Tells a cluster of short flags, such as `-fdx`.
 *
 * @param word  The word.
 * @return True for one.
 */

static bool short_flags(const char *word)
{
	static struct sp_re *re;

	return sp_re_fullmatch(compiled(&re, "-[a-zA-Z]+", 0), word) != NULL;
}

/**
 * @brief The host path of an object, its parent resolved but not itself.
 *
 * @param path  The object.
 * @return The path.
 */

static char *object_path(const char *path)
{
	return sp_path_join(sp_path_realpath(sp_path_dirname(path)), sp_path_basename(path), NULL);
}

/**
 * @brief The environment without the variables that steer git.
 *
 * @return "KEY=VALUE" items.
 */

static struct sp_strv *env_without_git(void)
{
	sp_val *environ_ = sp_environ();
	struct sp_strv *env = sp_strv_new();
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(environ_, key, value) {
		if (!sp_startswith(key, "GIT_"))
			sp_strv_push(env, sp_fmt("%s=%s", key, spv_as_str(value)));
	}

	return env;
}

/**
 * @brief What the `git clean` stages of a command would remove.
 *
 * The listing comes from the same command with -n, and each object is judged
 * as a deletion is: only the session's own objects may go. A clean whose
 * deletion set cannot be listed does not run.
 *
 * @param cmd      The command.
 * @param cwd      Where it starts.
 * @param targets  Receives the objects, as host paths.
 * @return The refusal; "" when the command may run; NULL with a pending error.
 */

static const char *git_clean_targets(const char *cmd, const char *cwd, struct sp_strv **targets)
{
	static const char *unlisted =
		"what this git clean would remove could not be listed, so it cannot run";
	struct sp_map *aliases = host_aliases();
	struct sp_vec *stages = stages_where(cmd, cwd, aliases);

	*targets = sp_strv_new();

	for (size_t s = 0; s < stages->len; s++) {
		struct stage_where *where = static_cast<struct stage_where*>(stages->items[s]);
		struct sp_strv *argv = where->argv, *directories = NULL, *arguments, *options, *run;
		struct sp_proc_opts popts = { 0 };
		struct sp_proc_result *listing;
		const char *directory = where->directory, *sub = NULL;
		struct sp_strv *lines;
		bool dry = false;
		ssize_t at;

		if (!sp_streq(argv->items[0], "git"))
			continue;

		if (!command_policy_git_command(st.command_policy, argv, &sub, &directories)) {
			if (sp_strv_contains(argv, "clean"))
				return "git clean with these options cannot be read here, so it cannot run";

			continue;
		}

		if (!sp_streq(sub, "clean"))
			continue;

		if (!directory || command_policy_steers_git(st.command_policy, cmd))
			return "what this git clean would remove cannot be read here, so it cannot run";

		for (size_t i = 0; i < argv->len; i++)
			if (sp_re_search(unread_word_re(), argv->items[i]))
				return "what this git clean would remove cannot be read here, so it "
				       "cannot run";

		for (size_t i = 0; directories && i < directories->len; i++)
			directory = sp_path_normpath(sp_path_join(
				directory, host_path(aliases, directories->items[i]), NULL));

		at = sp_strv_index(argv, "clean");
		arguments = sp_strv_slice(argv, at + 1, SP_END);
		options = sp_strv_new();

		/* A dry run removes nothing. */

		for (size_t i = 0; i < arguments->len; i++) {
			const char *word = arguments->items[i];

			if (sp_streq(word, "--"))
				continue;

			if (sp_streq(word, "-n") || sp_streq(word, "--dry-run") ||
			    (short_flags(word) && sp_contains(word, "n")))
				dry = true;
		}

		if (dry)
			continue;

		for (size_t i = 0; i < arguments->len; i++) {
			const char *word = arguments->items[i];

			if (sp_streq(word, "-i") || sp_streq(word, "--interactive") ||
			    (short_flags(word) && sp_contains(word, "i")))
				return "an interactive git clean cannot run here";

			if (sp_streq(word, "-q") || sp_streq(word, "--quiet"))
				continue;

			sp_strv_push(options, short_flags(word) ? sp_replace(word, "q", "") : word);
		}

		run = sp_strv_of("git", "-c", "core.fsmonitor=false", "clean", "-n", NULL);
		sp_strv_extend(run, options);
		popts.cwd = directory;
		popts.capture_output = true;
		popts.text = true;
		popts.timeout = 60;
		popts.raise_timeout = true;
		popts.env = env_without_git();
		listing = sp_proc_run(run, &popts);

		if (!listing) {
			if (sp_err_is(&OSError) || sp_err_is(&TimeoutExpired)) {
				sp_err_clear();

				return unlisted;
			}

			return NULL;
		}

		if (listing->returncode != 0)
			return unlisted;

		lines = sp_splitlines(sp_or(listing->out, ""), false);

		for (size_t i = 0; i < lines->len; i++) {
			const char *name, *refusal;
			char *path;

			if (!sp_startswith(lines->items[i], "Would remove "))
				continue;

			name = lines->items[i] + strlen("Would remove ");
			path = sp_path_normpath(sp_path_join(directory, name, NULL));

			if (!provenance_known(path))
				return sp_fmt("git clean would remove %s, in a tree whose start state "
					      "is not known, so it cannot run", name);

			refusal = provenance_removal_refusal(path, sp_rstrip_chars(name, "/"));

			if (!sp_empty(refusal))
				return sp_fmt("git clean: %s. git clean removes only what this "
					      "session created",
					      target_policy_deletion_set_refusal(refusal));

			sp_strv_push(*targets, object_path(path));
		}
	}

	return "";
}

/**
 * @brief The objects of a command that only removes named objects.
 *
 * @param cmd      The command.
 * @param cwd      Where it starts.
 * @param targets  Receives the objects, as host paths, when every one was
 *                 created in this session; empty otherwise.
 * @return A refusal naming the first object that was not; "" otherwise.
 */

static const char *session_cleanup(const char *cmd, const char *cwd, struct sp_strv **targets)
{
	struct sp_vec *plan = command_policy_cleanup_plan(st.command_policy, cmd);
	struct sp_strv *found = sp_strv_new();
	struct sp_map *aliases;
	const char *directory;

	*targets = sp_strv_new();

	if (!plan)
		return "";

	aliases = host_aliases();
	directory = host_path(aliases, cwd);

	for (size_t i = 0; i < plan->len; i++) {
		struct command_policy_cleanup_step *step = static_cast<struct command_policy_cleanup_step*>(plan->items[i]);

		if (sp_streq(step->kind, "cd")) {
			directory = sp_path_normpath(sp_path_join(
				directory, host_path(aliases, step->words->items[0]), NULL));
			continue;
		}

		for (size_t k = 0; k < step->words->len; k++) {
			const char *word = step->words->items[k];
			char *path = sp_path_normpath(sp_path_join(directory,
								   host_path(aliases, word), NULL));
			const char *refusal;

			if (!sp_fs_lexists(path))
				continue;

			/* With no start state for the tree, nothing is the session's. */

			if (!provenance_known(path))
				return "";

			refusal = provenance_removal_refusal(path, word);

			if (!sp_empty(refusal))
				return sp_fmt("%s. A command removes only what this session created; "
					      "a file from the start state is deleted with delete_file.",
					      refusal);

			sp_strv_push(found, object_path(path));
		}
	}

	*targets = found;

	return "";
}

/**
 * @brief A refusal that names the turn's own limit, not the session's launch mode.
 *
 * @param result  The policy's refusal.
 * @param missing Capability values the turn lacks.
 * @param kind    The limit: "request", "gate" or "role".
 * @param reason  Why the turn set it.
 * @return A copy of the refusal with its summary replaced.
 */

static struct tool_result *restricted_refusal(const struct tool_result *result,
					      const struct sp_set *missing, const char *kind,
					      const char *reason)
{
	struct tool_result *copy = SP_NEW(struct tool_result);
	const char *advice = "";

	if (sp_streq(kind, "request"))
		advice = "Do not try another spelling of the change: answer with "
			 "what you found and what you would change. A command "
			 "that needs only the workspace still runs, with the trees "
			 "read-only. A later request that does not prohibit changes "
			 "can make them.";
	else if (sp_streq(kind, "gate"))
		advice = "Writes open once the planned change is recorded and its "
			 "sources read; continue the investigation first.";
	else if (sp_streq(kind, "role"))
		advice = "Report what you found to the main agent instead.";

	*copy = *result;
	copy->summary = sp_rstrip(sp_fmt(
		"required capabilities are not allowed: %s for this turn, "
		"because %s. The session's %s mode does not "
		"lift a limit the turn itself set. %s",
		sp_join(", ", sp_set_sorted(missing)), reason,
		execution_mode_str(st.execution_mode), advice));

	return copy;
}

/**
 * @brief The pattern of the line of a session script that enters its directory.
 *
 * @return The pattern.
 */

static struct sp_re *session_cd_re(void)
{
	static struct sp_re *re;

	return compiled(&re, "^builtin cd -- (.+) \\|\\| exit 126$", SP_RE_M);
}

/**
 * @brief Decides where a terminal command starts.
 *
 * The session's directory is carried from one command to the next, but the
 * sandbox is built anew for each. A directory outside the trees is bound
 * read-only; one that is gone, or that no read may reach, gives way to the
 * workspace root.
 *
 * @param cwd    Directory the session is in; may be NULL or "".
 * @param bind   Receives a path to bind for the command, or NULL.
 * @param moved  Receives why the start differs from `cwd`; "" when it does not.
 * @return Where the command starts.
 */

const char *session_workspace_session_start(const char *cwd, const char **bind,
					    const char **moved)
{
	const char *root = NULL, *target, *refusal = "";

	ensure_init();
	*bind = NULL;
	*moved = "";

	if (st.workspace)
		root = workspace_effective_mount_root(st.workspace->root, NULL);

	if (sp_empty(cwd) || !root || sp_streq(sp_path_normpath(cwd), sp_path_normpath(root)))
		return cwd;

	if (command_policy_inside_sandbox(st.command_policy, cwd)) {
		const char *resolved = session_workspace_resolve_path(cwd);
		bool reachable = resolved && sp_fs_is_dir(resolved);

		if (!resolved)
			sp_err_clear();

		if (reachable)
			return cwd;

		*moved = "it no longer exists";

		return root;
	}

	target = command_policy_outside_read_target(st.command_policy, cwd, &refusal);
	sp_err_clear();

	if (target && sp_fs_is_dir(target)) {
		*bind = target;

		return cwd;
	}

	*moved = !sp_empty(refusal) ? sp_rstrip_chars(refusal, ".") : "it no longer exists";

	return root;
}

/**
 * @brief Replacement callback that returns its context verbatim.
 *
 * @param m    The match.
 * @param ctx  The replacement text.
 * @return The replacement.
 */

static char *literal_repl(const struct sp_match *m, void *ctx)
{
	return sp_strdup(static_cast<const char*>(ctx));
}

/**
 * @brief The session script, entering `start` where it would have failed on `cwd`.
 *
 * @param script  The session script.
 * @param cwd     Directory it would have entered.
 * @param start   Directory to enter instead.
 * @param reason  Why `cwd` cannot be entered.
 * @return The script.
 */

static char *start_elsewhere(const char *script, const char *cwd, const char *start,
			     const char *reason)
{
	char *notice = sp_fmt("spear: the session directory %s is not reachable (%s); "
			      "this command runs in %s", cwd, reason, start);
	char *line = sp_fmt("{ printf '%%s\\n' %s >&2; builtin cd -- %s; } || exit 126",
			    sp_shlex_quote(notice), sp_shlex_quote(start));

	return sp_re_sub_fn(session_cd_re(), literal_repl, line, script, 1);
}

/** What tells one state of a file from the next. */

struct file_state {
	int kind; /**< 0: absent; 1: looked at; 2: could not be looked at, unequal to all. */
	struct sp_stat st;
};

/**
 * @brief Takes the state of a file.
 *
 * @param path  The file.
 * @return The state.
 */

static struct file_state *file_state(const char *path)
{
	struct file_state *state = SP_NEW(struct file_state);

	if (sp_fs_stat(path, &state->st) == 0) {
		state->kind = 1;
	} else {
		state->kind = sp_err_is(&FileNotFoundError) ? 0 : 2;
		sp_err_clear();
	}

	return state;
}

/**
 * @brief Tells whether two states of a file differ.
 *
 * @param a  One state.
 * @param b  The other.
 * @return True when they differ.
 */

static bool file_state_differs(const struct file_state *a, const struct file_state *b)
{
	if (a->kind == 2 || b->kind == 2 || a->kind != b->kind)
		return true;

	if (a->kind == 0)
		return false;

	return a->st.mode != b->st.mode || a->st.size != b->st.size ||
	       a->st.mtime_ns != b->st.mtime_ns || a->st.ctime_ns != b->st.ctime_ns ||
	       a->st.ino != b->st.ino;
}

/**
 * @brief The files a command names as written inside the workspace.
 *
 * One outside the workspace is left out: a write there changes no delivered
 * source.
 *
 * @param cmd  The command.
 * @param cwd  Where it starts; may be NULL.
 * @param ok   Receives false when they cannot all be named.
 * @return The files (struct verdict_write_target *, host paths); NULL with a
 *         pending error.
 */

static struct sp_vec *watched_writes(const char *cmd, const char *cwd, bool *ok)
{
	struct sp_vec *targets, *found = sp_vec_new();

	*ok = false;

	if (!st.workspace)
		return found;

	targets = verdict_write_targets(cmd, !sp_empty(cwd) ? cwd : st.workspace->root);

	if (!targets)
		return sp_err() ? NULL : found;

	for (size_t i = 0; i < targets->len; i++) {
		struct verdict_write_target *target = static_cast<struct verdict_write_target*>(targets->items[i]);
		const char *host = workspace_from_mount_path(st.workspace, target->path, NULL);

		if (workspace_containing_root(st.workspace, host)) {
			struct verdict_write_target *copy = SP_NEW(struct verdict_write_target);

			copy->stage = target->stage;
			copy->path = host;
			sp_vec_push(found, copy);
		}
	}

	*ok = true;

	return found;
}

/**
 * @brief The named files whose state is no longer the one recorded before.
 *
 * A directory named as a destination counts as changed: its own state stays
 * the same when a file in it is overwritten.
 *
 * @param named   The files (struct verdict_write_target *).
 * @param states  Path to its state before (struct file_state *).
 * @return A list of [stage, path] pairs.
 */

static sp_val *seen_writes(const struct sp_vec *named, const struct sp_map *states)
{
	sp_val *seen = spv_list();

	for (size_t i = 0; i < named->len; i++) {
		struct verdict_write_target *target = static_cast<struct verdict_write_target*>(named->items[i]);

		if (sp_fs_is_dir(target->path) ||
		    file_state_differs(file_state(target->path), static_cast<const struct file_state*>(sp_map_get(states, target->path))))
			spv_append(seen, spv_list_of(2, spv_int(target->stage),
						     spv_str(target->path)));
	}

	return seen;
}

/**
 * @brief Labels a path relative to the root holding it, or as it is.
 *
 * @param path  The path.
 * @return The label.
 */

static const char *label(const char *path)
{
	char *rel = workspace_relative(st.workspace, path);

	if (!rel) {
		sp_err_clear();

		return path;
	}

	return rel;
}

/**
 * @brief Joins the labels of the first paths of a list.
 *
 * @param paths  The paths.
 * @param n      How many to name.
 * @return The labels, comma separated.
 */

static char *labels(const struct sp_strv *paths, size_t n)
{
	struct sp_strv *out = sp_strv_new();

	for (size_t i = 0; i < paths->len && i < n; i++)
		sp_strv_push(out, label(paths->items[i]));

	return sp_join(", ", out);
}

/**
 * @brief Audits one record with paths and the command, nothing else.
 *
 * @param action    Name of the action.
 * @param mode      Execution mode in force.
 * @param paths     Paths concerned.
 * @param cmd       The command.
 * @param approved  Whether it was approved.
 * @param status    Status of the result.
 * @param summary   Summary of the result.
 * @return 0, or -1 with a pending error.
 */

static int audit_command_record(const char *action, enum execution_mode mode,
				const struct sp_strv *paths, const char *cmd, bool approved,
				const char *status, const char *summary)
{
	struct audit_logger_record_mutation_opts opts = { 0 };

	opts.paths = paths;
	opts.command = cmd;

	return audit(action, mode, spv_bool(approved), tool_result_new(status, summary), &opts);
}

/**
 * @brief Undoes what a command did to the attach state and reports what a build broke.
 *
 * After a successful updiff the attached tree is recorded as the state its
 * series reproduces.
 *
 * @param cmd              The command.
 * @param result           Its result.
 * @param mode             Execution mode in force.
 * @param attach_before    Attach state before the command.
 * @param objects_before   Start-state objects present before a build.
 * @param pristine_before  Pristine state before a build.
 * @param started          When the command started.
 * @param builds           Whether the command builds.
 * @return The result, notes added to its error output; NULL with a pending error.
 */

static struct tool_result *attach_and_build_effects(const char *cmd, struct tool_result *result,
						    enum execution_mode mode,
						    const struct sp_map *attach_before,
						    const struct sp_strv *objects_before,
						    const struct sp_map *pristine_before,
						    double started, bool builds)
{
	struct sp_strv *notes = sp_strv_new();
	struct sp_strv *restored = attach_control_enforce(attach_before, builds);
	struct tool_result *copy;

	if (restored && restored->len) {
		sp_strv_push(notes, sp_fmt("policy: the attach state is control-plane metadata; "
					   "restored %s", labels(restored, 5)));

		if (audit_command_record("attach_metadata_restored", mode, restored, cmd, false,
					 "denied",
					 "attach metadata changed by a command, restored") < 0)
			return NULL;
	}

	if (builds) {
		struct sp_strv *bad;

		attach_control_pin_pristine(pristine_before);
		bad = attach_control_violations(attach_control_removed_by(objects_before));

		if (bad && bad->len) {
			sp_strv_push(notes, sp_fmt("policy violation: the build removed %zu object(s) "
						   "of the start state it does not own (sources, not "
						   "build output): %s", bad->len, labels(bad, 5)));

			if (audit_command_record("build_effect_violation", mode,
						 sp_strv_slice(bad, 0, 200), cmd, false, "denied",
						 sp_fmt("build removed %zu start-state source objects",
							bad->len)) < 0)
				return NULL;
		}

		if (sp_streq(result->status, "ok") &&
		    (!result->exit_code || spv_as_int(result->exit_code, -1) == 0)) {
			struct sp_strv *recipes = attach_control_updiff_recipes(
				command_policy_stage_argvs(st.command_policy, cmd, 0));

			for (size_t i = 0; recipes && i < recipes->len; i++) {
				const char *recipe = recipes->items[i];
				struct attach_control_refresh_result *r =
					attach_control_refresh(recipe, started);
				struct persistence_check_verification *check;

				if (!r)
					return NULL;

				check = r->check;

				if (check) {
					if (audit_command_record(
						    "persistence_verification", mode, NULL, cmd,
						    check->verified, check->verified ? "ok" : "denied",
						    persistence_check_verification_summary(check)) < 0)
						return NULL;

					if (!check->verified) {
						char *shown = sp_join(
							"; ", sp_strv_slice(check->differences, 0, 5));

						sp_strv_push(notes, sp_fmt(
							"SPEAR did not record the attached tree of %s: "
							"%s%s. The updiff captured what it could, the "
							"attach guard stays in force, and a re-attach "
							"will refuse until the series reproduces the tree",
							recipe, r->why,
							*shown ? sp_fmt(" (%s)", shown) : ""));
					}
				}

				if (!sp_empty(r->written)) {
					sp_strv_push(notes, sp_fmt(
						"SPEAR recorded the attached tree of %s as the state "
						"its patch series now reproduces (%s): the next attach "
						"re-attaches from the series", recipe, label(r->written)));

					if (audit_command_record(
						    "attach_state_refresh", mode,
						    sp_strv_of(r->written, NULL), cmd, true, "ok",
						    sp_fmt("trusted attach-state refresh after updiff "
							   "of %s", recipe)) < 0)
						return NULL;
				} else if (audit_command_record(
						   "attach_state_refresh", mode, NULL, cmd, false,
						   "denied",
						   sp_fmt("no refresh after updiff of %s: %s", recipe,
							  r->why)) < 0) {
					return NULL;
				}
			}
		}
	}

	if (!notes->len)
		return result;

	copy = SP_NEW(struct tool_result);
	*copy = *result;
	copy->stderr = sp_cat(!sp_empty(result->stderr) ? sp_cat(result->stderr, "\n", NULL) : "",
			      sp_join("\n", notes), NULL);

	return copy;
}

/**
 * @brief Tells whether every capability of one set is in another.
 *
 * @param a  The set.
 * @param b  The other one.
 * @return True when a is a subset of b.
 */

static bool subset(const struct sp_set *a, const struct sp_set *b)
{
	return sp_set_issubset(a, b);
}

/**
 * @brief Runs a shell command through classification, authorisation and the sandbox.
 *
 * The command is what is classified and authorised. `exec_cmd`, when given,
 * runs in its place: the same command inside a script the harness built,
 * judged as the script it runs in. `effects` receives under "written" a list
 * of [stage, file] pairs for the files the command names as written and did
 * change, when they could all be named and looked at.
 *
 * @param cmd   The command.
 * @param opts  Optional arguments; NULL for the defaults.
 * @return The structured result, a refusal included; NULL with a pending error.
 */

struct tool_result *
session_workspace_run_cmd_result(const char *cmd,
				 const struct session_workspace_run_cmd_result_opts *opts)
{
	static const struct session_workspace_run_cmd_result_opts defaults = { .need_confirm = true };
	struct audit_logger_record_mutation_opts aopts = { 0 };
	struct execution_profile_from_capabilities_opts popts = { 0 };
	struct command_assessment *assessment;
	struct authorization_result *authorization;
	struct sp_set *missing, *granted, *available;
	struct sp_strv *cleanup, *protected_ = sp_strv_new(), *git_dirs = sp_strv_new();
	struct execution_profile *profile;
	struct tool_result *availability, *result;
	const char *exec_cmd, *cwd, *start_bind = NULL, *recognised, *base_cwd, *kind, *reason;
	enum execution_mode mode;
	bool read_only_test = false, sandboxed = false, builds;

	ensure_init();

	if (!opts)
		opts = &defaults;

	/* A gateway command that arrives here came from a runtime without a gateway. */

	recognised = host_commands_recognised(cmd);

	if (recognised)
		return tool_result_new("denied", sp_fmt("%s is not available on this runtime; "
							"nothing was run", recognised));

	mode = opts->execution_mode ? *opts->execution_mode : st.execution_mode;
	exec_cmd = opts->exec_cmd;
	cwd = opts->cwd;
	kind = sp_or(opts->restriction_kind, "");
	reason = sp_or(opts->restriction_reason, "");

	if (!sp_empty(exec_cmd) && !sp_empty(cwd)) {
		const char *moved;
		const char *start = session_workspace_session_start(cwd, &start_bind, &moved);

		if (*moved)
			exec_cmd = start_elsewhere(exec_cmd, cwd, start, moved);

		cwd = start;
	}

	assessment = !sp_empty(exec_cmd) ? command_policy_classify_script(st.command_policy, cmd)
					 : command_policy_classify(st.command_policy, cmd);

	if (!assessment)
		return NULL;

	if (start_bind && !sp_strv_contains(assessment->host_read_paths, start_bind)) {
		struct sp_strv *reads = sp_strv_copy(assessment->host_read_paths);

		sp_strv_push(reads, start_bind);
		assessment = command_policy_with_host_reads(st.command_policy, assessment, reads);
	}

	authorization = command_policy_authorize(st.command_policy, assessment, mode, approve_cb,
						 NULL);

	if (!authorization)
		return NULL;

	available = command_policy_available_capabilities(st.command_policy, mode);
	missing = sp_set_difference(assessment->required_capabilities, available);

	/*
	 * A turn told not to change anything may still run what it looks with,
	 * under the session's own mode, the trees mounted read-only.
	 */

	if (!authorization_result_allowed(authorization) && sp_streq(kind, "request") &&
	    st.execution_mode != EXECUTION_MODE_SAFE &&
	    subset(missing, sp_set_of(cap(TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE), NULL))) {
		struct authorization_result *widened = command_policy_authorize(
			st.command_policy, assessment, st.execution_mode, approve_cb, NULL);

		if (!widened)
			return NULL;

		if (authorization_result_allowed(widened)) {
			authorization = widened;
			read_only_test = true;
		}
	}

	/* A command that only removes what this session created gets delete_file's authority. */

	cleanup = sp_strv_new();
	base_cwd = !sp_empty(cwd) ? cwd : (st.workspace ? st.workspace->root : NULL);

	if (assessment->classification == COMMAND_CLASSIFICATION_DANGEROUS && st.workspace) {
		const char *refusal = session_cleanup(cmd, base_cwd, &cleanup);

		if (!sp_empty(refusal)) {
			authorization = authorization_result_new(
				tool_result_new("denied", sp_fmt("command denied: %s", refusal)), NULL);
		} else if (cleanup->len) {
			struct command_assessment *copy = SP_NEW(struct command_assessment);

			*copy = *assessment;
			copy->classification = COMMAND_CLASSIFICATION_WORKSPACE_MUTATING;
			copy->reason = "session cleanup";
			copy->required_capabilities = sp_set_of(
				cap(TOOL_PRIMITIVES_CAPABILITY_FILESYSTEM_READ),
				cap(TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE),
				cap(TOOL_PRIMITIVES_CAPABILITY_SHELL_COMPLEX), NULL);
			assessment = copy;
			authorization = command_policy_authorize(st.command_policy, assessment, mode,
								 approve_cb, NULL);

			if (!authorization)
				return NULL;
		}
	}

	/* The other route to a deletion: git clean removes only what this session created. */

	if (authorization_result_allowed(authorization) && st.workspace) {
		struct sp_strv *cleaned;
		const char *refusal = git_clean_targets(cmd, base_cwd, &cleaned);

		if (!refusal)
			return NULL;

		if (*refusal)
			authorization = authorization_result_new(
				tool_result_new("denied", sp_fmt("command denied: %s", refusal)), NULL);
		else
			sp_strv_extend(cleanup, cleaned);
	}

	if (authorization->result) {
		if (assessment->classification != COMMAND_CLASSIFICATION_READ_ONLY ||
		    sp_set_len(assessment->required_capabilities)) {
			aopts.command = cmd;
			aopts.required_capabilities = assessment->required_capabilities;
			aopts.granted_capabilities = authorization->granted_capabilities;

			if (audit("command", mode, spv_bool(false), authorization->result, &aopts) < 0)
				return NULL;
		}

		if (*kind && sp_set_len(missing) &&
		    sp_streq(authorization->result->status, "denied") &&
		    assessment->classification != COMMAND_CLASSIFICATION_DANGEROUS &&
		    subset(missing, command_policy_available_capabilities(st.command_policy,
									  st.execution_mode)))
			return restricted_refusal(authorization->result, missing, kind, reason);

		return authorization->result;
	}

	granted = authorization->granted_capabilities ? sp_set_copy(authorization->granted_capabilities)
						      : sp_set_new();

	if (read_only_test)
		sp_set_del(granted, cap(TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE));

	/* SPEAR_SANDBOX_NETWORK=all gives every command the network; --no-network still closes it. */

	if (sp_streq(sp_lower(sp_strip(sp_or(getenv("SPEAR_SANDBOX_NETWORK"), ""))), "all") &&
	    sp_set_has(available, cap(TOOL_PRIMITIVES_CAPABILITY_NETWORK)))
		sp_set_add(granted, cap(TOOL_PRIMITIVES_CAPABILITY_NETWORK));

	builds = command_policy_builds(st.command_policy, cmd);

	/* What the command names that no tool may change is bound read-only under it. */

	if (sp_set_has(granted, cap(TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE)) && st.workspace) {
		struct sp_map *aliases = host_aliases();
		const char *tmpdir = st.command_runner->sandbox
					     ? bubblewrap_sandbox_session_tmpdir(st.command_runner->sandbox)
					     : NULL;
		struct sp_strv *files;
		struct sp_vec *steps;

		if (tmpdir)
			sp_map_set(aliases, sandbox_spec_new()->tmpdir, (void *)tmpdir);

		files = write_protection_command_files(cmd, workspace_roots(st.workspace), base_cwd,
						       builds, aliases);

		if (!files)
			return NULL;

		for (size_t i = 0; i < files->len; i++) {
			const char *path = files->items[i];
			bool removed = false;

			for (size_t k = 0; k < cleanup->len; k++)
				if (sp_streq(path, cleanup->items[k]) ||
				    sp_startswith(path, sp_cat(cleanup->items[k], "/", NULL)))
					removed = true;

			if (!removed)
				sp_strv_push(protected_, path);
		}

		/* A git command keeps its own repository's records, when run as itself. */

		steps = command_policy_git_writes(st.command_policy, cmd);

		if (steps && steps->len && !git_is_steered(cmd, exec_cmd, aliases))
			git_dirs = write_protection_git_dirs(steps, workspace_roots(st.workspace),
							     base_cwd, aliases);
	}

	popts.git_dirs = git_dirs;
	popts.guard_outputs = !builds;
	popts.protected_paths = protected_;
	popts.cleanup_paths = cleanup;
	profile = execution_profile_from_capabilities(
		granted,
		sp_set_has(granted, cap(TOOL_PRIMITIVES_CAPABILITY_HOST_READ))
			? assessment->host_read_paths : NULL,
		&popts);

	if (!profile)
		return NULL;

	/* Every authorised command crosses the same execution boundary. */

	availability = tool_runtime_command_runner_ensure_sandbox(st.command_runner, st.workspace,
								  profile);

	if (!availability)
		return NULL;

	if (tool_result_ok(availability)) {
		struct bubblewrap_sandbox *sandbox = st.command_runner->sandbox;
		bool watched = sp_set_has(granted, cap(TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE)) &&
			       st.workspace;
		struct sp_map *attach_before = watched ? attach_control_snapshot() : sp_map_new();
		struct sp_strv *objects_before = watched && builds
							 ? attach_control_present_start_objects()
							 : sp_strv_new();
		struct sp_map *pristine_before = watched && builds ? attach_control_pristine_state()
								   : sp_map_new();
		double started = attach_control_now();
		struct sp_map *states = sp_map_new();
		struct sp_vec *named = NULL;
		int64_t default_timeout = 0, default_chars = 0;
		struct sp_strv *argv;
		bool named_ok = false;

		if (!sp_empty(exec_cmd))
			argv = tool_primitives_shell_argv(exec_cmd, true);
		else if (assessment->classification != COMMAND_CLASSIFICATION_SHELL_COMPLEX)
			argv = sp_strv_copy(assessment->argv);
		else
			argv = tool_primitives_shell_argv(cmd, true);

		if (opts->effects) {
			named = watched_writes(cmd, cwd, &named_ok);

			if (!named)
				return NULL;

			for (size_t i = 0; named_ok && i < named->len; i++) {
				struct verdict_write_target *target = static_cast<struct verdict_write_target*>(named->items[i]);

				sp_map_set(states, target->path, file_state(target->path));
			}
		}

		if (sandbox) {
			default_timeout = sandbox->timeout_seconds;
			default_chars = sandbox->max_output_chars;

			if (opts->timeout)
				sandbox->timeout_seconds = opts->timeout;

			if (opts->output_chars)
				sandbox->max_output_chars = default_chars > opts->output_chars
								    ? default_chars
								    : opts->output_chars;
		}

		result = tool_runtime_command_runner_run_sandboxed(st.command_runner, st.workspace,
								   argv, profile, availability,
								   opts->cancellation);

		if (sandbox) {
			sandbox->timeout_seconds = default_timeout;
			sandbox->max_output_chars = default_chars;
		}

		if (!result)
			return NULL;

		if (opts->effects && named_ok)
			spv_set(opts->effects, "written", seen_writes(named, states));

		if (watched) {
			result = attach_and_build_effects(cmd, result, mode, attach_before,
							  objects_before, pristine_before, started,
							  builds);

			if (!result)
				return NULL;
		}

		/* A clone adds a repository, a build a generated tree: the next command must see them. */

		if (builds || command_policy_writes_git(st.command_policy, cmd))
			write_protection_forget();

		sandboxed = true;
	} else {
		result = availability;

		if (opts->effects)
			spv_set(opts->effects, "written", spv_list());
	}

	/* A read that left the declared trees is recorded even though it only reads. */

	if (assessment->classification != COMMAND_CLASSIFICATION_READ_ONLY ||
	    sp_set_has(assessment->required_capabilities, cap(TOOL_PRIMITIVES_CAPABILITY_NETWORK)) ||
	    sp_set_has(assessment->required_capabilities, cap(TOOL_PRIMITIVES_CAPABILITY_HOST_READ))) {
		struct audit_logger_record_mutation_opts done = { 0 };

		done.command = cmd;
		done.sandboxed = spv_bool(sandboxed);
		done.required_capabilities = assessment->required_capabilities;
		done.granted_capabilities = granted;
		done.execution_profile = execution_profile_audit_metadata(profile);

		if (audit("command", mode, spv_bool(true), result, &done) < 0)
			return NULL;
	}

	if (sp_streq(result->status, "timeout")) {
		const char *hint = "";

		/* An actionable message, so the model does not re-run the same blind command. */

		if (sp_startswith(sp_lstrip(cmd), "find "))
			hint = " — a find over the whole tree is too slow here. Restrict "
			       "the start path (e.g. so3/usr/src, so3/so3, avz, build/"
			       "meta-*), and/or prune heavy dirs: "
			       "find <dir> -name '<pat>' -not -path '*/build/tmp/*' "
			       "-not -path '*/.git/*'. Or grep -rn '<sym>' <subdir>.";

		return tool_result_new("timeout", sp_fmt("timed out (%llds)%s",
							 (long long)(opts->timeout ? opts->timeout : 45),
							 hint));
	}

	return result;
}

/**
 * @brief Renders a command result as the text the model and the operator read.
 *
 * @param result  The result.
 * @return Output, then error output, then the exit status when it is a failure.
 */

char *session_workspace_command_result_text(const struct tool_result *result)
{
	char *out;

	if (sp_streq(result->status, "timeout"))
		return sp_fmt("ERROR: %s", result->summary);

	out = sp_strdup(sp_or(result->stdout, ""));

	if (!sp_empty(result->stderr))
		out = sp_cat(out, *out ? "\n" : "", result->stderr, NULL);

	if (result->exit_code) {
		int64_t code = spv_as_int(result->exit_code, 0);

		if (code != 0 && code != SESSION_WORKSPACE_SIGPIPE_EXIT)
			out = sp_fmt("%s\n(exit %lld)", out, (long long)code);
	}

	if (sp_streq(result->status, "ok"))
		return *out ? out : sp_strdup("(empty)");

	return *out ? out : tool_result_to_legacy_text(result);
}

/**
 * @brief Runs a shell command and renders its result as text.
 *
 * @param cmd           The command.
 * @param need_confirm  Stated by callers; the policy decides.
 * @return The text; NULL with a pending error.
 */

char *session_workspace_run_cmd(const char *cmd, bool need_confirm)
{
	struct session_workspace_run_cmd_result_opts opts = { .need_confirm = need_confirm };
	struct tool_result *result = session_workspace_run_cmd_result(cmd, &opts);

	if (!result)
		return NULL;

	return session_workspace_command_result_text(result);
}

/**
 * @brief Number of leading spaces of a line.
 *
 * @param line  The line.
 * @return The count.
 */

static size_t leading_spaces(const char *line)
{
	return strspn(line, " ");
}

/**
 * @brief The indent unit of space-indented lines: their smallest leading-space count.
 *
 * @param lines  The lines.
 * @return The unit; 4 when no line is space-indented.
 */

static size_t detect_space_unit(const struct sp_strv *lines)
{
	size_t best = 0;

	for (size_t i = 0; i < lines->len; i++) {
		const char *l = lines->items[i];
		size_t unit;

		if (l[0] != ' ' || !*sp_strip(l))
			continue;

		unit = leading_spaces(l);

		if (unit && (!best || unit < best))
			best = unit;
	}

	return best ? best : 4;
}

/**
 * @brief Converts each line's leading spaces to tabs, `space_unit` spaces a tab.
 *
 * Used when the model writes space indentation for a tab-indented file.
 *
 * @param text        The text.
 * @param space_unit  Spaces per tab.
 * @return The text.
 */

static char *reindent_to_tabs(const char *text, size_t space_unit)
{
	struct sp_strv *lines = sp_split(text, "\n");
	struct sp_strv *out = sp_strv_new();

	for (size_t i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		size_t nlead = leading_spaces(line);

		if (nlead)
			sp_strv_push(out, sp_cat(sp_repeat("\t", nlead / space_unit),
						 sp_repeat(" ", nlead % space_unit), line + nlead,
						 NULL));
		else
			sp_strv_push(out, line);
	}

	return sp_join("\n", out);
}

/**
 * @brief A line with its blank runs collapsed, for an indentation-blind comparison.
 *
 * @param s  The line.
 * @return The canonical line.
 */

static char *canon(const char *s)
{
	static struct sp_re *re;

	return sp_re_sub(compiled(&re, "[ \\t]+", 0), " ", sp_strip(s), 0);
}

/**
 * @brief Replaces once: exactly, else over a window of lines that ignores indentation.
 *
 * The replacement is re-indented to the file's style.
 *
 * @param content   The file.
 * @param old_text  Text to replace.
 * @param new_text  Its replacement.
 * @param mode      Receives "exact" or "fuzzy", or why nothing was replaced:
 *                  "ambiguous", "notfound" or "empty".
 * @return The new content; NULL when nothing was replaced.
 */

static char *fuzzy_replace(const char *content, const char *old_text, const char *new_text,
			   const char **mode)
{
	size_t c = sp_count(content, old_text);
	struct sp_strv *flines, *olines, *ocanon, *hits, *out;
	int64_t n, i;
	bool file_is_tab = false;
	const char *nt;

	if (c == 1) {
		*mode = "exact";

		return sp_replace_n(content, old_text, new_text, 1);
	}

	if (c > 1) {
		*mode = "ambiguous";

		return NULL;
	}

	flines = sp_split(content, "\n");
	olines = sp_split(sp_rstrip_chars(old_text, "\n"), "\n");
	n = (int64_t)olines->len;

	if (!n) {
		*mode = "empty";

		return NULL;
	}

	ocanon = sp_strv_new();

	for (int64_t k = 0; k < n; k++)
		sp_strv_push(ocanon, canon(olines->items[k]));

	hits = sp_strv_new();

	for (i = 0; i < (int64_t)flines->len - n + 1; i++) {
		bool same = true;

		for (int64_t k = 0; k < n && same; k++)
			same = sp_streq(canon(flines->items[i + k]), ocanon->items[k]);

		if (same)
			sp_strv_push(hits, sp_int_str(i));
	}

	if (hits->len != 1) {
		*mode = hits->len ? "ambiguous" : "notfound";

		return NULL;
	}

	i = sp_to_int(hits->items[0]);

	for (int64_t k = 0; k < n; k++) {
		const char *line = flines->items[i + k];
		size_t lead = strlen(line) - strlen(sp_lstrip(line));

		if (memchr(line, '\t', lead))
			file_is_tab = true;
	}

	nt = file_is_tab ? reindent_to_tabs(new_text, detect_space_unit(olines)) : new_text;
	out = sp_strv_slice(flines, 0, i);
	sp_strv_extend(out, sp_split(nt, "\n"));
	sp_strv_extend(out, sp_strv_slice(flines, i + n, SP_END));
	*mode = "fuzzy";

	return sp_join("\n", out);
}

/** The write of session_workspace_edit_file(). */

struct text_write {
	const char *path;
	const char *text;
};

/**
 * @brief Writes a whole file as text.
 *
 * @param ctx  A struct text_write.
 * @return 0, or -1 with a pending error.
 */

static int apply_text_write(void *ctx)
{
	struct text_write *w = static_cast<struct text_write*>(ctx);

	return sp_fs_write_text(w->path, w->text);
}

/**
 * @brief Replaces one occurrence of a text in a file of the workspace.
 *
 * An exact match is tried first, then one that ignores indentation, so a
 * model that writes spaces can edit a file indented with tabs. Success rests
 * on reading the file back, not on the write call.
 *
 * @param path               Name or partial path of the file.
 * @param old_text           Existing text, which must identify one place.
 * @param new_text           Its replacement.
 * @param execution_context  Context of the tool call, for the checkpoint; may be NULL.
 * @return A text starting with "OK:", "ERROR:" or "CANCELLED"; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

char *session_workspace_edit_file(const char *path, const char *old_text, const char *new_text,
				  struct tool_execution_context *execution_context)
{
	const char *fpath, *protected_, *mode;
	char *content, *new_content, *relpath, *success, *text;
	struct tool_result *blocked;
	struct text_write w;
	struct mutation_outcome *outcome;
	bool ok;

	ensure_init();

	if (!*sp_strip(sp_or(path, "")))
		return sp_strdup("ERROR: no path given. Pass the file path, e.g. "
				 "edit_file(path='so3/usr/src/ping.c', old_text=..., "
				 "new_text=...).");

	if (sp_empty(old_text))
		return sp_strdup("ERROR: old_text is empty. edit_file needs the EXACT existing "
				 "text to replace (a few unique lines). For a brand-new file "
				 "use write_file; to add at the end use append_file.");

	if (!session_workspace_resolve_path(path)) {
		char *msg;

		if (!sp_err_is(&PathPolicyError))
			return NULL;

		msg = sp_fmt("ERROR: %s", sp_err_msg());
		sp_err_clear();

		return msg;
	}

	fpath = session_workspace_find_file(path);

	if (!fpath)
		return sp_err() ? NULL : sp_fmt("ERROR: file not found: %s", path);

	/* A bad path can fuzzy-resolve to a snapshot copy, generated output or git metadata. */

	protected_ = target_policy_refusal(fpath, path, true, false);

	if (!protected_)
		return NULL;

	if (*protected_)
		return sp_fmt("ERROR: %s.", protected_);

	content = sp_fs_read_text_ex(fpath, SP_DECODE_STRICT, false);

	if (!content)
		return NULL;

	/* The comparison is exact: a whitespace-only edit is a real edit. */

	if (sp_streq(old_text, new_text))
		return sp_strdup("ERROR: old_text and new_text are identical — this edit would "
				 "change nothing. To INSERT text, old_text must be the existing "
				 "line(s) at the insertion point and new_text those SAME lines "
				 "with the new content added — not the new content alone.");

	new_content = fuzzy_replace(content, old_text, new_text, &mode);

	if (new_content && sp_streq(new_content, content))
		return sp_strdup("ERROR: this edit produces no change to the file (no-op). "
				 "If you meant to INSERT, include the surrounding line(s) in "
				 "both old_text and new_text so the difference is the addition. "
				 "Otherwise skip it, or edit the lines that actually need "
				 "changing.");

	if (!new_content) {
		if (sp_streq(mode, "ambiguous"))
			return sp_strdup("ERROR: old_text is not unique (matches several places). "
					 "Add a few more surrounding lines so it identifies ONE "
					 "spot.");

		/* Show the real end of the file, so a retry anchors on actual text. */

		return sp_fmt("ERROR: text not found in %s. The OLD block does not "
			      "exist in the file — do NOT guess content. The file "
			      "actually ends with:\n...\n%s\n"
			      "If you are ADDING a new section, use APPEND:%s "
			      "instead of EDIT.", path, sp_cpslice(content, -1200, SP_END), path);
	}

	relpath = sp_path_relpath(fpath, st.project_root);
	blocked = session_workspace_authorize_mutation(
		sp_fmt("Modify " C_BOLD "%s" C_RST " ?", relpath), "edit_file",
		sp_strv_of(fpath, NULL), NULL);

	if (blocked)
		return tool_result_to_legacy_text(blocked);

	if (!session_workspace_capture_checkpoint_path(execution_context, fpath)) {
		session_workspace_audit_rejected_mutation("edit_file", "checkpoint capture failed",
							  sp_strv_of(fpath, NULL));

		return sp_fmt("ERROR: the checkpoint could not capture %s before the "
			      "edit, so the change could not be made rollback-able; "
			      "nothing was written", path);
	}

	success = sp_fmt("OK: %s updated%s (verified)", relpath,
			 sp_streq(mode, "fuzzy") ? " (matched ignoring indentation)" : "");
	w.path = fpath;
	w.text = new_content;

	/* Success rests on the readback, not on the write call. */

	text = session_workspace_verify_write(execution_context, "edit_file", fpath, new_content,
					      apply_text_write, &w, "edit", success, &ok, &outcome);

	return text;
}

/**
 * @brief The pattern of a mail address, its domain captured.
 *
 * @return The pattern.
 */

static struct sp_re *email_domain_re(void)
{
	static struct sp_re *re;

	return compiled(&re, "[\\w.+-]+@([\\w.-]+)", 0);
}

/**
 * @brief The file's leading block comment, verbatim.
 *
 * @param text  The file; may be NULL.
 * @return The comment with its surrounding blanks; "" when the file does not
 *         start with one.
 */

static const char *leading_comment(const char *text)
{
	static struct sp_re *re;
	struct sp_match *m = sp_re_match(compiled(&re, "\\s*/\\*.*?\\*/\\s*", SP_RE_S),
					 sp_or(text, ""));

	return m ? sp_match_group(m, 0) : "";
}

/**
 * @brief Whose copyright headers this deployment may rewrite.
 *
 * @return Names and mail domains from SPEAR_COPYRIGHT_OWNERS, lower case;
 *         empty when unset, which treats every existing header as third-party.
 */

const struct sp_strv *session_workspace_copyright_owners(void)
{
	static struct sp_strv *owners;
	struct sp_strv *parts;

	if (owners)
		return owners;

	owners = sp_strv_new();
	parts = sp_split(sp_or(getenv("SPEAR_COPYRIGHT_OWNERS"), ""), ",");

	for (size_t i = 0; i < parts->len; i++) {
		char *part = sp_strip(parts->items[i]);

		if (*part)
			sp_strv_push(owners, sp_lower(part));
	}

	return owners;
}

/**
 * @brief Puts a third-party copyright header back after a full rewrite.
 *
 * Only a header that belongs to this deployment may be rewritten.
 *
 * @param old   Content of the file before.
 * @param new_  Content proposed.
 * @return `new_`, or `new_` under the original header.
 */

const char *session_workspace_preserve_third_party_header(const char *old, const char *new_)
{
	const struct sp_strv *owners = session_workspace_copyright_owners();
	const char *old_hdr = leading_comment(old), *new_hdr;
	struct sp_strv *domains;
	char *lowered;

	if (!*old_hdr || !sp_contains(sp_lower(old_hdr), "copyright"))
		return new_;

	domains = sp_re_findall(email_domain_re(), old_hdr);
	lowered = sp_lower(old_hdr);

	for (size_t i = 0; i < owners->len; i++) {
		if (sp_contains(lowered, owners->items[i]))
			return new_;

		for (size_t k = 0; k < domains->len; k++)
			if (sp_endswith(domains->items[k], owners->items[i]))
				return new_;
	}

	new_hdr = leading_comment(new_);

	if (sp_streq(sp_strip(new_hdr), sp_strip(old_hdr)))
		return new_;

	return sp_cat(old_hdr, *new_hdr ? new_ + strlen(new_hdr) : new_, NULL);
}

/**
 * @brief Programs that only read.
 *
 * @return Their names.
 */

const struct sp_set *session_workspace_readonly_bins(void)
{
	static struct sp_set *bins;

	if (!bins)
		bins = sp_set_of("cat", "ls", "grep", "egrep", "fgrep", "find", "head", "tail", "wc",
				 "stat", "file", "pwd", "tree", "du", "df", "which", "type",
				 "readlink", "basename", "dirname", "md5sum", "sha256sum", "diff",
				 "sort", "uniq", "cut", "awk", "sed", NULL);

	return bins;
}

/**
 * @brief Subcommands of git that only read.
 *
 * @return Their names.
 */

const struct sp_set *session_workspace_git_readonly(void)
{
	static struct sp_set *subcommands;

	if (!subcommands)
		subcommands = sp_set_of("status", "log", "diff", "show", "branch", "ls-files",
					"blame", "describe", "rev-parse", "reflog", "stash", NULL);

	return subcommands;
}

/**
 * @brief Command policy of the session.
 *
 * @return The policy, bound to the workspace.
 */

struct command_policy *session_workspace_command_policy(void)
{
	ensure_init();

	return st.command_policy;
}

/**
 * @brief Command runner of the session, with its sandbox.
 *
 * @return The runner.
 */

struct tool_runtime_command_runner *session_workspace_command_runner(void)
{
	ensure_init();

	return st.command_runner;
}

/**
 * @brief Replaces the command runner of the session.
 *
 * @param runner  New runner; may be NULL.
 */

void session_workspace_set_command_runner(struct tool_runtime_command_runner *runner)
{
	ensure_init();
	st.command_runner = runner;
}

/**
 * @brief Tells whether every stage of a pipeline is a known read-only command.
 *
 * Any redirection or substitution makes it false.
 *
 * @param cmd  The command.
 * @return True when it only reads.
 */

bool session_workspace_is_readonly_cmd(const char *cmd)
{
	struct sp_strv *segments;

	if (sp_re_search_p("[><]|\\$\\(|`", 0, cmd))
		return false;

	if (sp_re_search_p("\\bsed\\b[^|;&]*-i", 0, cmd))
		return false;

	segments = sp_re_split_p("\\||&&|;", 0, cmd, 0);

	for (size_t i = 0; i < segments->len; i++) {
		struct sp_strv *tok = sp_split(sp_strip(segments->items[i]), NULL);

		if (!tok->len)
			continue;

		if (sp_streq(tok->items[0], "cd"))
			continue;

		if (sp_streq(tok->items[0], "git")) {
			if (tok->len > 1 && sp_set_has(session_workspace_git_readonly(), tok->items[1]) &&
			    !sp_streq(tok->items[1], "stash"))
				continue;

			return false;
		}

		if (!sp_set_has(session_workspace_readonly_bins(), tok->items[0]))
			return false;
	}

	return true;
}

/**
 * @brief Removes the indentation every line of a wrapped diff shares.
 *
 * A diff that sat inside a markup block arrives indented, and its markers
 * must be in column 0. A diff with a header in column 0 is left alone.
 *
 * @param diff_text  The diff.
 * @return The diff.
 */

static char *dedent_diff(const char *diff_text)
{
	struct sp_strv *lines = sp_split(diff_text, "\n");
	struct sp_strv *prefixes = sp_strv_new(), *out;
	char *common;

	for (size_t i = 0; i < lines->len; i++) {
		const char *l = lines->items[i];

		if (*sp_strip(l))
			sp_strv_push(prefixes, sp_strndup(l, strlen(l) - strlen(sp_lstrip(l))));
	}

	if (!prefixes->len)
		return sp_strdup(diff_text);

	for (size_t i = 0; i < lines->len; i++) {
		const char *l = lines->items[i];

		if (sp_startswith(l, "@@ ") || sp_startswith(l, "--- ") || sp_startswith(l, "+++ "))
			return sp_strdup(diff_text);
	}

	common = sp_path_commonprefix(prefixes);

	if (!*common)
		return sp_strdup(diff_text);

	out = sp_strv_new();

	for (size_t i = 0; i < lines->len; i++) {
		const char *l = lines->items[i];

		sp_strv_push(out, *sp_strip(l) ? l + strlen(common) : l);
	}

	return sp_join("\n", out);
}

/**
 * @brief Runs one patch program on a diff, for session_workspace_apply_unified_diff().
 *
 * @param argv       The program.
 * @param diff_text  Its input.
 * @param who        Name of the attempt, prefixed to its error.
 * @param errs       Receives the error of a failed attempt.
 * @return True when the program succeeded; false otherwise, and with a
 *         pending error when it could not be judged.
 */

static bool run_patch(struct sp_strv *argv, const char *diff_text, const char *who,
		      struct sp_strv *errs)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *r;

	opts.input = diff_text;
	opts.capture_output = true;
	opts.text = true;
	opts.cwd = st.project_root;
	opts.timeout = 20;
	opts.raise_timeout = true;
	r = sp_proc_run(argv, &opts);

	if (!r) {
		if (sp_err_is(&OSError) || sp_err_is(&TimeoutExpired)) {
			sp_strv_push(errs, sp_fmt("%s: %s", who, sp_err_msg()));
			sp_err_clear();
		}

		return false;
	}

	if (r->returncode == 0)
		return true;

	sp_strv_push(errs, sp_fmt("%s: %s", who,
				  sp_cpslice(sp_strip(!sp_empty(r->err) ? r->err : sp_or(r->out, "")),
					     0, 200)));

	return false;
}

/**
 * @brief Applies a unified diff to a file of the workspace.
 *
 * Tolerant: removes the indentation of a wrapped diff, tries `patch` with
 * fuzz, then `git apply --recount`, which repairs wrong hunk line numbers.
 *
 * @param fpath      The file.
 * @param diff_text  The diff.
 * @return A text starting with "OK:" or "ERROR:".
 */

char *session_workspace_apply_unified_diff(const char *fpath, const char *diff_text)
{
	struct sp_strv *errs = sp_strv_new();
	char *path, *diff, *relpath;

	ensure_init();
	path = workspace_resolve(st.workspace, fpath, true);

	if (!path) {
		char *msg;

		if (!sp_err_is(&PathPolicyError))
			return NULL;

		msg = sp_fmt("ERROR: %s", sp_err_msg());
		sp_err_clear();

		return msg;
	}

	if (!sp_fs_is_file(path))
		return sp_fmt("ERROR: file not found: %s", path);

	diff = dedent_diff(diff_text);

	if (!sp_endswith(diff, "\n"))
		diff = sp_cat(diff, "\n", NULL);

	relpath = sp_path_relpath(path, st.project_root);

	/* patch ignores the diff's path headers; fuzz tolerates line drift, -l whitespace. */

	if (run_patch(sp_strv_of("patch", "--fuzz=3", "-l", "-N", "-r", "/dev/null", path, NULL),
		      diff, "patch", errs))
		return sp_fmt("OK: %s patched", relpath);

	if (sp_err())
		return NULL;

	/* git apply --recount recomputes hunk line counts, even outside a repository. */

	if (run_patch(sp_strv_of("git", "apply", "--recount", "--unidiff-zero",
				 "--ignore-whitespace", "-p0", "--directory", sp_path_dirname(path),
				 NULL),
		      diff, "git", errs))
		return sp_fmt("OK: %s patched (git apply)", relpath);

	if (sp_err())
		return NULL;

	return sp_fmt("ERROR: could not apply the diff to %s (%s). "
		      "Make a SMALL edit_file (exact old_text/new_text) instead, or "
		      "write_file with the full new content.", relpath, sp_join(" | ", errs));
}

/**
 * @brief Tells whether a path lies in a snapshot copy, never to be written into.
 *
 * @param p  Path.
 * @return True when it does.
 */

bool session_workspace_is_excluded_path(const char *p)
{
	return target_policy_is_snapshot(p);
}

/**
 * @brief Emits a checkpoint trace event for a tool call.
 *
 * @param context   Context of the call.
 * @param status    Status of the event.
 * @param metadata  Its metadata.
 */

static void trace_checkpoint(struct tool_execution_context *context, enum event_status status,
			     sp_val *metadata)
{
	struct trace_fields fields = { 0 };

	if (!context->trace)
		return;

	fields.status = status;
	fields.action_id = context->action_id;
	fields.metadata = metadata;
	trace_emitter_emit(context->trace, EVENT_TYPE_CHECKPOINT_PATH_CAPTURED, context->task_id,
			   &fields);
}

/**
 * @brief Captures a file in the turn's checkpoint, right before it is changed.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param path     The file.
 * @return False when the capture failed: the caller must not mutate, because
 *         the change could not be undone. True without a checkpoint.
 */

bool session_workspace_capture_checkpoint_path(struct tool_execution_context *context,
					       const char *path)
{
	struct checkpoint_path *item;

	if (!context || !context->checkpoint_manager || !context->checkpoint)
		return true;

	item = checkpoint_manager_capture(context->checkpoint_manager, context->checkpoint, path);

	if (!item) {
		if (!sp_err_is(&Exception))
			return false;

		sp_err_clear();
		trace_checkpoint(context, EVENT_STATUS_FAILED,
				 spv_dict_of("capture_failed", spv_bool(true), "path", spv_str(path),
					     NULL));

		return false;
	}

	trace_checkpoint(context, EVENT_STATUS_OK,
			 spv_dict_of("checkpoint_id", spv_str(context->checkpoint->checkpoint_id),
				     "path", spv_str(item->relative_path),
				     "original_exists", spv_bool(item->original_exists), NULL));

	return true;
}

/**
 * @brief Drops this turn's cached command output after something wrote a file.
 *
 * After a mutation a cached read is a lie the model cannot detect. Only the
 * command results go; the sentinels stay.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param keep     Key of a result to keep, or NULL.
 */

void session_workspace_forget_cached_reads(struct tool_execution_context *context,
					   const char *keep)
{
	struct sp_strv *keys;

	/* The reserved keys start with \001 and stay: they are not command results. */

	if (!context || !context->cache)
		return;

	keys = spv_keys(context->cache);

	for (size_t i = 0; i < keys->len; i++) {
		const char *key = keys->items[i];

		if (key[0] != '\001' && !sp_streq(key, keep))
			spv_del(context->cache, key);
	}
}

/**
 * @brief Records that a file just changed: checkpoint it, forget stale reads.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param path     The file.
 * @return False when the checkpoint refused to record the observed effect,
 *         which the caller must surface as a recovery failure.
 */

bool session_workspace_record_mutation(struct tool_execution_context *context, const char *path)
{
	const char *action_id;

	session_workspace_forget_cached_reads(context, NULL);

	if (!context || !context->checkpoint_manager || !context->checkpoint)
		return true;

	action_id = context->action_id ? context->action_id : tracing_new_action_id("mutation");

	if (checkpoint_manager_record_mutation(context->checkpoint_manager, context->checkpoint,
					       path, action_id, MUTATION_TYPE_NONE) < 0) {
		/* The write landed and was verified: the turn loses /undo for it, and says so. */

		if (!sp_err_is(&Exception))
			return false;

		sp_err_clear();
		trace_checkpoint(context, EVENT_STATUS_FAILED,
				 spv_dict_of("record_failed", spv_bool(true), "path", spv_str(path),
					     NULL));

		return false;
	}

	return true;
}

/**
 * @brief Audits what was observed, not what was asked.
 *
 * @param action   Name of the action.
 * @param outcome  What was observed.
 * @param path     Path it acted on.
 */

static void audit_observed_effect(const char *action, const struct mutation_outcome *outcome,
				  const char *path)
{
	struct audit_logger_record_mutation_opts opts = { 0 };
	const char *status = "failed";
	char *summary;

	switch (outcome->effect) {
	case MUTATION_EFFECT_CHANGED:
		status = "ok";
		summary = sp_fmt("%s: %s", outcome->path,
				 !sp_empty(outcome->detail) ? outcome->detail : "observed");
		break;
	case MUTATION_EFFECT_NOOP:
		status = "ok";
		summary = sp_cat("no change observed: ", outcome->detail, NULL);
		break;
	case MUTATION_EFFECT_FAILED:
		summary = sp_strdup(outcome->detail);
		break;
	case MUTATION_EFFECT_PARTIAL:
		summary = sp_cat("PARTIAL mutation: ", outcome->detail, NULL);
		break;
	default:
		summary = sp_cat("verification failed: ", outcome->detail, NULL);
		break;
	}

	opts.paths = sp_strv_of(path, NULL);

	if (audit(action, st.execution_mode, spv_bool(true),
		  tool_result_new(status, sp_cpslice(summary, 0, 500)), &opts) < 0)
		audit_lost(action);
}

/**
 * @brief Records and audits an observed effect of an action on a path.
 *
 * The checkpoint and the read caches follow the observation, not the verdict:
 * a partial or unverified mutation that was seen to change the file still
 * invalidates the turn's reads and still lands in the checkpoint.
 *
 * @param context          Context of the tool call; may be NULL.
 * @param action           Name of the action.
 * @param path             Path it acted on.
 * @param outcome          What was observed.
 * @param invalidate_only  The checkpoint does not hold the target: only empty
 *                         the stale reads.
 * @return The outcome, marked as a recovery failure when the checkpoint
 *         could not record an observed change.
 */

struct mutation_outcome *session_workspace_record_effect(struct tool_execution_context *context,
							 const char *action, const char *path,
							 struct mutation_outcome *outcome,
							 bool invalidate_only)
{
	struct mutation_outcome *copy;
	bool recorded = true;

	ensure_init();
	audit_observed_effect(action, outcome, path);

	if (outcome->observed) {
		if (invalidate_only)
			session_workspace_forget_cached_reads(context, NULL);
		else
			recorded = session_workspace_record_mutation(context, path);
	}

	if (!outcome->observed || recorded)
		return outcome;

	copy = SP_NEW(struct mutation_outcome);
	*copy = *outcome;
	copy->recovery_failed = true;
	copy->detail = sp_strip_chars(sp_cat(sp_or(outcome->detail, ""),
					     " -- and the checkpoint could not record "
					     "the change, so /undo does not hold what the file held "
					     "before", NULL),
				      " -");

	return copy;
}

/**
 * @brief Fills `{verb}` and `{detail}` in one of the refusal templates.
 *
 * Each placeholder is replaced once, in a single pass, so a detail holding
 * braces is written as it is.
 *
 * @param template  The template.
 * @param verb      The action.
 * @param detail    What was observed.
 * @return The text.
 */

static char *fill(const char *template_, const char *verb, const char *detail)
{
	struct sp_buf *out = sp_buf_new();
	const char *p = template_;

	while (*p) {
		if (sp_startswith(p, "{verb}")) {
			sp_buf_add(out, verb);
			p += strlen("{verb}");
		} else if (sp_startswith(p, "{detail}")) {
			sp_buf_add(out, detail);
			p += strlen("{detail}");
		} else {
			sp_buf_addc(out, *p++);
		}
	}

	return sp_buf_str(out);
}

/**
 * @brief Words one outcome for the model.
 *
 * @param outcome  What was observed.
 * @param verb     The action, as the text names it.
 * @param success  The line for a change that was observed and recorded.
 * @param ok       Receives whether the outcome counts as a success.
 * @return The text.
 */

char *session_workspace_mutation_text(const struct mutation_outcome *outcome, const char *verb,
				      const char *success, bool *ok)
{
	const char *detail = sp_or(outcome->detail, "");

	if (outcome->effect == MUTATION_EFFECT_CHANGED) {
		if (outcome->recovery_failed) {
			*ok = false;

			return sp_cat(fill(SESSION_WORKSPACE_RECOVERY_REFUSAL, verb,
					   *detail ? detail : "content changed"),
				      " Inspect the file before trusting it.", NULL);
		}

		*ok = true;

		return sp_strdup(success);
	}

	if (outcome->effect == MUTATION_EFFECT_NOOP) {
		*ok = true;

		return sp_fmt("OK (no change): %s left the file exactly as it was -- %s.", verb,
			      detail);
	}

	*ok = false;

	return sp_cat(fill(SESSION_WORKSPACE_VERIFICATION_REFUSAL, verb, detail),
		      outcome->observed ? " The file WAS observed to change; /undo restores what it "
					  "held before." : "", NULL);
}

/**
 * @brief Records an outcome and words it, shared by both write boundaries.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param action   Name of the action.
 * @param path     The file.
 * @param outcome  What was observed; NULL with a pending error.
 * @param verb     The action as the text names it; NULL for "write".
 * @param success  The line for a verified write; NULL for the usual one.
 * @param ok       Receives whether the write counts as a success.
 * @param out      Receives what was observed.
 * @return The text; NULL with a pending error.
 */

static char *finish_write(struct tool_execution_context *context, const char *action,
			  const char *path, struct mutation_outcome *outcome, const char *verb,
			  const char *success, bool *ok, struct mutation_outcome **out)
{
	bool dummy;

	if (!outcome)
		return NULL;

	outcome = session_workspace_record_effect(context, action, path, outcome, false);

	if (out)
		*out = outcome;

	return session_workspace_mutation_text(
		outcome, verb ? verb : "write",
		success ? success : sp_fmt("OK: %s on %s (verified)", action, path),
		ok ? ok : &dummy);
}

/**
 * @brief The boundary for one file write: verify on disk, then record and audit.
 *
 * @param context    Context of the tool call; may be NULL.
 * @param action     Name of the action.
 * @param path       The file.
 * @param intended   The exact text the file must hold; NULL when only
 *                   observation counts.
 * @param raw_write  Performs the write.
 * @param ctx        Passed to `raw_write`.
 * @param verb       The action, as the text names it; NULL for "write".
 * @param success    The line for a verified write; NULL for the usual one.
 * @param ok         Receives whether the write counts as a success.
 * @param outcome    Receives what was observed.
 * @return The text for the model; NULL with a pending error.
 */

char *session_workspace_verify_write(struct tool_execution_context *context, const char *action,
				     const char *path, const char *intended,
				     session_workspace_raw_fn raw_write, void *ctx,
				     const char *verb, const char *success, bool *ok,
				     struct mutation_outcome **outcome)
{
	return finish_write(context, action, path,
			    mutation_boundary_write_and_verify(path, intended, raw_write, ctx, NULL),
			    verb, success, ok, outcome);
}

/**
 * @brief The same for intended content given as exact bytes.
 *
 * @param context    Context of the tool call; may be NULL.
 * @param action     Name of the action.
 * @param path       The file.
 * @param intended   The exact bytes the file must hold; NULL when only
 *                   observation counts.
 * @param raw_write  Performs the write.
 * @param ctx        Passed to `raw_write`.
 * @param verb       The action, as the text names it; NULL for "write".
 * @param success    The line for a verified write; NULL for the usual one.
 * @param ok         Receives whether the write counts as a success.
 * @param outcome    Receives what was observed.
 * @return The text for the model; NULL with a pending error.
 */

char *session_workspace_verify_write_bytes(struct tool_execution_context *context,
					   const char *action, const char *path,
					   const struct sp_bytes *intended,
					   session_workspace_raw_fn raw_write, void *ctx,
					   const char *verb, const char *success, bool *ok,
					   struct mutation_outcome **outcome)
{
	return finish_write(context, action, path,
			    mutation_boundary_write_and_verify_bytes(path, intended, raw_write, ctx),
			    verb, success, ok, outcome);
}

/**
 * @brief The boundary for one deletion: verify the absence, then record and audit.
 *
 * @param context          Context of the tool call; may be NULL.
 * @param action           Name of the action.
 * @param path             The path to delete.
 * @param raw_delete       Performs the deletion.
 * @param ctx              Passed to `raw_delete`.
 * @param verb             The action, as the text names it; NULL for "delete".
 * @param tree             A recursive removal, whose failure can be partial.
 * @param invalidate_only  The checkpoint does not hold the target.
 * @param ok               Receives whether the deletion counts as a success.
 * @param outcome          Receives what was observed.
 * @return The text for the model; NULL with a pending error.
 */

char *session_workspace_verify_delete(struct tool_execution_context *context, const char *action,
				      const char *path, session_workspace_raw_fn raw_delete,
				      void *ctx, const char *verb, bool tree,
				      bool invalidate_only, bool *ok,
				      struct mutation_outcome **outcome)
{
	struct mutation_outcome *o = mutation_boundary_delete_and_verify(path, raw_delete, ctx, tree);
	bool dummy;

	if (!ok)
		ok = &dummy;

	if (!o)
		return NULL;

	o = session_workspace_record_effect(context, action, path, o, invalidate_only);

	if (outcome)
		*outcome = o;

	if (!verb)
		verb = "delete";

	if (o->effect == MUTATION_EFFECT_CHANGED) {
		if (o->recovery_failed) {
			*ok = false;

			return sp_fmt("OK but RECOVERY FAILED: %s is verified absent, and the "
				      "checkpoint could not record the deletion -- /undo does NOT "
				      "hold the content that was there. The deletion is not a "
				      "verified completion.", path);
		}

		*ok = true;

		return sp_fmt("OK: %sd %s (verified absent)", verb, path);
	}

	if (o->effect == MUTATION_EFFECT_NOOP) {
		*ok = true;

		return sp_fmt("OK (no change): %s was already absent; nothing was "
			      "observed to change.", path);
	}

	*ok = false;

	return sp_cat(fill(SESSION_WORKSPACE_VERIFICATION_REFUSAL, verb, sp_or(o->detail, "")),
		      o->observed ? " Part of the tree may still be gone; /undo restores what "
				    "was captured before." : "", NULL);
}

/**
 * @brief The boundary for a mutation whose intended bytes are unknown.
 *
 * The observed change is the only claim success may rest on.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param action   Name of the action.
 * @param path     The file.
 * @param raw      Applies the change.
 * @param ctx      Passed to `raw`.
 * @param verb     The action, as the text names it; NULL for "apply".
 * @param success  The line for an observed change; NULL for the usual one.
 * @param ok       Receives whether the change counts as a success.
 * @param outcome  Receives what was observed.
 * @return The text for the model; NULL with a pending error.
 */

char *session_workspace_verify_change(struct tool_execution_context *context, const char *action,
				      const char *path, session_workspace_raw_change_fn raw,
				      void *ctx, const char *verb, const char *success, bool *ok,
				      struct mutation_outcome **outcome)
{
	struct mutation_outcome *o = mutation_boundary_observe_change(path, raw, ctx);
	const char *line;
	bool dummy;

	if (!ok)
		ok = &dummy;

	if (!o)
		return NULL;

	o = session_workspace_record_effect(context, action, path, o, false);

	if (outcome)
		*outcome = o;

	if (!verb)
		verb = "apply";

	line = success ? success : sp_fmt("OK: %s applied (verified changed)", verb);

	if (o->effect == MUTATION_EFFECT_CHANGED) {
		if (o->recovery_failed) {
			*ok = false;

			return sp_cat(line, "\n",
				      fill(SESSION_WORKSPACE_RECOVERY_REFUSAL, verb,
					   sp_or(o->detail, "")), NULL);
		}

		*ok = true;

		return sp_strdup(line);
	}

	if (o->effect == MUTATION_EFFECT_NOOP) {
		*ok = true;

		return sp_fmt("OK (no change): %s was observed unchanged; nothing was "
			      "applied.", path);
	}

	*ok = false;

	return fill(SESSION_WORKSPACE_VERIFICATION_REFUSAL, verb, sp_or(o->detail, ""));
}
