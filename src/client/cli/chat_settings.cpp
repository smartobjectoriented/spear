/* SPDX-License-Identifier: Apache-2.0 */
/* Session settings: flags made environment, and the paths derived from it. */

#include <client/cli/chat_settings.h>

#include <stdlib.h>

#include <common/sp_fs.h>

#include <client/context/context_engine.h>
#include <client/harness/sandbox/tool_runtime.h>
#include <client/standard/standard_commands.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_tools.h>
#include <client/state/result_store.h>
#include <client/state/session_store.h>
#include <client/state/state_paths.h>
#include <client/retrieval/vector_store.h>
#include <client/state/tracing.h>
#include <client/training/training_store.h>

/*
 * These settings are flags and not only environment variables because a
 * variable suits a machine-wide default and not a choice made for one run:
 * nothing in --help mentions a variable, and a run configured by variables
 * leaves no reviewable trace beside the other flags.
 */

static const struct chat_settings_env_option env_options[] = {
	{ "--api-base", "SPEAR_API_BASE", "OpenAI-compatible endpoint URL" },
	{ "--ctx", "SPEAR_CTX",
	  "context window in tokens (default: asked of the server, else 32768)" },
	{ "--max-tokens", "SPEAR_MAX_TOKENS", "cap on one reply" },
	{ "--thinking", "SPEAR_THINKING", "unrestricted (default), off or bounded" },
	{ "--thinking-budget", "SPEAR_THINKING_BUDGET",
	  "reasoning tokens per model call, with --thinking bounded" },
	{ "--temp", "SPEAR_TEMP", "sampling temperature (default 0.25)" },
	{ "--max-tool-rounds", "SPEAR_MAX_TOOL_ROUNDS", "tool rounds per task" },
	{ "--max-commands", "SPEAR_MAX_COMMANDS", "bash commands per task" },
	{ "--operator", "SPEAR_OPERATOR", "operator name recorded in the audit trail" },
	{ "--state-dir", "SPEAR_STATE_DIR", "where the session ACCUMULATES" },
	{ "--corpus-root", "SPEAR_CORPUS_ROOT", "prefix for relative corpus paths" },
	{ "--db-path", "SPEAR_DB_PATH", "vector store directory" },
	{ "--embed-remote", "SPEAR_EMBED_REMOTE", "ssh host that embeds the corpora" },
	{ "--trace-file", "SPEAR_TRACE_FILE", "runtime trace destination" },
	{ "--session", "SPEAR_SESSION",
	  "open this named conversation of the corpus instead of its "
	  "default one; each is held by one spear-chat at a time" },
	{ "--record", "SPEAR_RECORD_TURNS", "record this session's model turns to a file" },
	{ "--replay", "SPEAR_REPLAY_TURNS",
	  "replay a recorded file instead of calling the model" },
	{ "--standard-embed-model", "SPEAR_STANDARD_EMBED_MODEL",
	  "embedding model for /standard indexes" },
	{ "--standard-embed-revision", "SPEAR_STANDARD_EMBED_REVISION",
	  "its pinned revision (required with the model)" },
	{ "--standard-embed-remote", "SPEAR_STANDARD_EMBED_REMOTE",
	  "ssh host allowed to embed a PUBLIC standard" },
	{ "--standard-embed-device", "SPEAR_STANDARD_EMBED_DEVICE",
	  "cpu (default) or cuda, for a local standard build" },
	{ NULL, NULL, NULL },
};

static const struct chat_settings_env_switch env_switches[] = {
	{ "--trace", "SPEAR_TRACE", "1", "record a runtime JSONL trace" },
	{ "--fresh", "SPEAR_FRESH", "1",
	  "start without this corpus's stored conversation, and "
	  "leave it as it is; knowledge, rules and configuration "
	  "still apply" },
	{ NULL, NULL, NULL, NULL },
};

/* 0 before the settings are settled, 1 while they are being, 2 once done. */

static int settled;

static const char *app_dir;
static const char *root_dir;
static const char *llama_server_url;
static const char *test_state;
static const char *db_path;
static const char *rules_dir;
static const char *state_dir;
static const char *shipped_db_path;
static const char *project_db_path;
static const char *learned_rules_file;
static struct audit_logger *audit_logger;
static struct trace_emitter *trace;
static struct context_engine *context_engine;
static struct result_store *result_store;
static struct file_session_store *session_store;
static const char *checkpoint_root;
static bool training_capture_enabled;
static struct training_store *training_store;
static struct standard_store *standard_store;
static struct standard_operator *standard_operator;
static struct standard_tool_service *standard_tool_service;

/**
 * @brief Reads an environment variable that counts only when it is not empty.
 *
 * @param name  Variable name.
 * @return Its value; NULL when unset or empty.
 */

static const char *env_nonempty(const char *name)
{
	const char *value = sp_env_get(name, NULL);

	return sp_empty(value) ? NULL : value;
}

/**
 * @brief Ends the program on an error nothing above could handle.
 *
 * The settings are settled before the program has anything to fall back on:
 * a pending error here is reported as it stands, with status 1.
 */

static void die_on_error(void)
{
	if (!sp_err())
		return;

	if (sp_err_is(&SystemExit))
		fprintf(stderr, "%s\n", sp_err_msg());
	else
		fprintf(stderr, "%s\n", sp_err_format());

	exit(1);
}

/**
 * @brief Settles every value of this module, once.
 *
 * In this order: the settings flags leave the arguments, the paths are
 * derived from the environment they went to, the state directory is created
 * and the stores are opened on it. A call made while this runs returns at
 * once: the paths a store asks for are already set when it is opened.
 */

static void settle(void)
{
	const struct sp_strv *recorded;
	struct sp_strv *remaining;
	struct sp_strv *again;
	const char *capture;

	if (settled)
		return;

	settled = 1;

	recorded = sp_app_argv();
	remaining = chat_settings_apply_env_options(sp_strv_slice(recorded, 1, SP_END));
	die_on_error();

	if (recorded->len > 0) {
		again = sp_strv_of(recorded->items[0], NULL);
		sp_strv_extend(again, remaining);
		sp_app_init((int)again->len, sp_strv_to_argv(again));
	}

	app_dir = sp_app_dir();
	root_dir = sp_path_dirname(app_dir);
	llama_server_url = sp_env_get("SPEAR_API_BASE", "http://127.0.0.1:8080/v1");

	/*
	 * A test run that names no index or state gets a temporary one: the
	 * defaults are this checkout's own index and state, which no test may
	 * write.
	 */

	test_state = state_paths_test_state_root();
	die_on_error();

	db_path = env_nonempty("SPEAR_DB_PATH");

	if (!db_path)
		db_path = vector_store_dir_in(sp_empty(test_state) ? app_dir : test_state);

	rules_dir = chat_settings_resource_dir("SPEAR_RULES_DIR", "rules.d");

	state_dir = env_nonempty("SPEAR_STATE_DIR");

	if (!state_dir)
		state_dir = sp_empty(test_state) ? app_dir : test_state;

	sp_fs_makedirs(state_dir, 0777, true);
	die_on_error();

	/*
	 * An image ships its index and names it here. What a session indexes
	 * then goes beside its other state, where it outlives the container,
	 * and is read before the shipped one. The indexers are separate
	 * programs and learn the place from the environment.
	 */

	shipped_db_path = sp_or(env_nonempty("SPEAR_SHIPPED_DB_PATH"), "");
	project_db_path = sp_or(env_nonempty("SPEAR_PROJECT_DB_PATH"), "");

	if (!sp_empty(shipped_db_path) && !env_nonempty("SPEAR_DB_PATH") &&
	    sp_empty(test_state)) {
		db_path = vector_store_dir_in(state_dir);
		sp_env_set("SPEAR_DB_PATH", db_path);
		die_on_error();
	}

	learned_rules_file = sp_fmt("%s/rules-learned.md", state_dir);

	audit_logger = audit_logger_new(sp_fmt("%s/audit/tool-actions.jsonl", state_dir));
	die_on_error();
	trace = tracing_create_trace_emitter(sp_fmt("%s/audit/runtime-trace.jsonl", state_dir),
					     NULL);
	die_on_error();
	context_engine = context_engine_new(NULL);
	die_on_error();
	result_store = result_store_new(sp_fmt("%s/audit/tool-results", state_dir));
	die_on_error();
	session_store = file_session_store_new(sp_fmt("%s/audit/sessions", state_dir));
	die_on_error();
	checkpoint_root = sp_fmt("%s/audit/checkpoints", state_dir);

	capture = sp_lower(sp_strip(sp_env_get("SPEAR_TRAINING_CAPTURE", "1")));
	training_capture_enabled = !(sp_streq(capture, "0") || sp_streq(capture, "false") ||
				     sp_streq(capture, "no") || sp_streq(capture, "off"));

	if (training_capture_enabled) {
		training_store = training_store_new(sp_fmt("%s/audit/training-data", state_dir));
		die_on_error();
	}

	/*
	 * SPEAR_STANDARDS_ROOT selects another standards store without moving
	 * anything else; the readers that do not come through here honour the
	 * same variable.
	 */

	standard_store = standard_store_new(sp_or(env_nonempty("SPEAR_STANDARDS_ROOT"),
						  sp_fmt("%s/standards", state_dir)));
	die_on_error();
	standard_operator = standard_operator_new(standard_store);
	die_on_error();
	standard_tool_service = standard_tool_service_new(standard_store, NULL);
	die_on_error();

	settled = 2;
}

/**
 * @brief Settles the session settings from the program's arguments.
 *
 * Moves the settings flags out of the arguments and into the environment,
 * derives every path of this module, creates the state directory and opens
 * the session's stores. Only the first call does anything. A program calls
 * it with its own arguments before anything else; when none did, the first
 * accessor below settles from the arguments sp_app_argv() holds.
 *
 * The arguments left are recorded again, so sp_app_argv() no longer shows
 * the settings flags afterwards.
 *
 * A settings flag left without its value ends the program with that message
 * and status 1, and so does a state directory that cannot be created.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments; argv[0] is the program name.
 */

void chat_settings_init(int argc, char **argv)
{
	if (settled)
		return;

	sp_app_init(argc, argv);
	settle();
}

/**
 * @brief Gives the program's arguments once the settings flags have left them.
 *
 * This is the list the rest of the client tests its own flags against: the
 * values of the settings flags would otherwise sit in it as bare words.
 *
 * @return The arguments after the program name: sp_app_argv() without its
 *         first item, in a list of its own.
 */

struct sp_strv *chat_settings_argv(void)
{
	settle();

	return sp_strv_slice(sp_app_argv(), 1, SP_END);
}

/**
 * @brief Gives the settings flags that carry a value.
 *
 * @return The table in declaration order, ended by an entry whose flag is
 *         NULL.
 */

const struct chat_settings_env_option *chat_settings_env_options(void)
{
	return env_options;
}

/**
 * @brief Gives the settings flags that carry no value.
 *
 * @return The table in declaration order, ended by an entry whose flag is
 *         NULL.
 */

const struct chat_settings_env_switch *chat_settings_env_switches(void)
{
	return env_switches;
}

/**
 * @brief Moves the settings flags into the environment, and out of the arguments.
 *
 * Out of the arguments deliberately: their values would otherwise sit there
 * as bare words, and several places test membership against that list.
 *
 * @param argv  Arguments, without the program name.
 * @return The arguments that are not settings flags, in order; NULL with a
 *         pending error.
 * @exception SystemExit when a flag that carries a value is the last
 *            argument; the message, "<flag> needs a value", is the payload.
 */

struct sp_strv *chat_settings_apply_env_options(const struct sp_strv *argv)
{
	struct sp_strv *remaining = sp_strv_new();
	size_t i = 0;

	while (argv && i < argv->len) {
		const char *item = argv->items[i++];
		const struct chat_settings_env_switch *sw;
		const struct chat_settings_env_option *option;

		for (sw = env_switches; sw->flag; sw++) {
			if (sp_streq(item, sw->flag))
				break;
		}

		if (sw->flag) {
			if (sp_env_set(sw->variable, sw->value) < 0)
				return NULL;

			continue;
		}

		for (option = env_options; option->flag; option++) {
			if (sp_streq(item, option->flag))
				break;
		}

		if (option->flag) {
			char *message;

			if (i >= argv->len) {
				message = sp_fmt("%s needs a value", item);

				return static_cast<struct sp_strv*>(sp_raise_with(&SystemExit, spv_str(message), "%s", message));
			}

			if (sp_env_set(option->variable, argv->items[i++]) < 0)
				return NULL;

			continue;
		}

		sp_strv_push(remaining, item);
	}

	return remaining;
}

/**
 * @brief Gives the directory the application ships in.
 *
 * Code, rules, skills, the index and the configuration files are anchored
 * here, so that moving the tree costs nothing.
 *
 * @return The application directory, without a trailing slash.
 */

const char *chat_settings_app_dir(void)
{
	settle();

	return app_dir;
}

/**
 * @brief Gives the directory that holds the application directory.
 *
 * @return The parent of chat_settings_app_dir().
 */

const char *chat_settings_root_dir(void)
{
	settle();

	return root_dir;
}

/**
 * @brief Gives the endpoint the model is reached at.
 *
 * @return SPEAR_API_BASE when set, else "http://127.0.0.1:8080/v1".
 */

const char *chat_settings_llama_server_url(void)
{
	settle();

	return llama_server_url;
}

/**
 * @brief Gives the directory of the retrieval index the session writes.
 *
 * @return SPEAR_DB_PATH when set; a temporary one in a test run; the state
 *         directory's own when an image ships its index
 *         (SPEAR_SHIPPED_DB_PATH); else the application directory's.
 */

const char *chat_settings_db_path(void)
{
	settle();

	return db_path;
}

/**
 * @brief Locates a shipped resource directory, relocatable by environment.
 *
 * Rules, skills and benches are content, not code: a deployment's own must
 * be reachable outside the checkout. The default is the directory in the
 * tree, so a plain checkout never points outside it. An empty value counts
 * as unset.
 *
 * @param env_var  Variable that relocates the directory.
 * @param name     Its name under the application directory.
 * @return The variable's value when set and not empty, else
 *         "<application directory>/<name>".
 */

char *chat_settings_resource_dir(const char *env_var, const char *name)
{
	const char *value = env_nonempty(env_var);

	if (value)
		return sp_strdup(value);

	return sp_fmt("%s/%s", chat_settings_app_dir(), name);
}

/**
 * @brief Gives the directory of the shipped rules.
 *
 * @return SPEAR_RULES_DIR when set and not empty, else rules.d under the
 *         application directory.
 */

const char *chat_settings_rules_dir(void)
{
	settle();

	return rules_dir;
}

/**
 * @brief Gives the directory everything the session accumulates lives under.
 *
 * History, knowledge, trajectories, the audit trail and the input history,
 * as opposed to what the session ships with. The directory exists once this
 * returns.
 *
 * @return SPEAR_STATE_DIR when set and not empty; a temporary one in a test
 *         run; else the application directory.
 */

const char *chat_settings_state_dir(void)
{
	settle();

	return state_dir;
}

/**
 * @brief Gives the index an image ships, read after the session's own.
 *
 * @return SPEAR_SHIPPED_DB_PATH, "" when unset.
 */

const char *chat_settings_shipped_db_path(void)
{
	settle();

	return shipped_db_path;
}

/**
 * @brief Gives the index a project ships.
 *
 * @return SPEAR_PROJECT_DB_PATH, "" when unset.
 */

const char *chat_settings_project_db_path(void)
{
	settle();

	return project_db_path;
}

/**
 * @brief Gives the file of the rules the user taught.
 *
 * Under the state directory and not beside the shipped rules, which live in
 * the image. Loaded after them, so a later line can qualify an earlier one.
 *
 * @return Path of rules-learned.md.
 */

const char *chat_settings_learned_rules_file(void)
{
	settle();

	return learned_rules_file;
}

/**
 * @brief Gives the session's audit trail of tool actions.
 *
 * @return The logger writing audit/tool-actions.jsonl under the state
 *         directory.
 */

struct audit_logger *chat_settings_audit_logger(void)
{
	settle();

	return audit_logger;
}

/**
 * @brief Gives the session's runtime trace.
 *
 * @return The emitter; it records to audit/runtime-trace.jsonl under the
 *         state directory when tracing is on, and nowhere otherwise.
 */

struct trace_emitter *chat_settings_trace(void)
{
	settle();

	return trace;
}

/**
 * @brief Gives the engine that composes every model request of the session.
 *
 * @return The context engine.
 */

struct context_engine *chat_settings_context_engine(void)
{
	settle();

	return context_engine;
}

/**
 * @brief Gives the store of tool results a later turn may read again.
 *
 * @return The store rooted at audit/tool-results under the state directory.
 */

struct result_store *chat_settings_result_store(void)
{
	settle();

	return result_store;
}

/**
 * @brief Gives the store of session records.
 *
 * @return The store rooted at audit/sessions under the state directory.
 */

struct file_session_store *chat_settings_session_store(void)
{
	settle();

	return session_store;
}

/**
 * @brief Gives the directory of the file checkpoints an undo restores from.
 *
 * @return audit/checkpoints under the state directory.
 */

const char *chat_settings_checkpoint_root(void)
{
	settle();

	return checkpoint_root;
}

/**
 * @brief Tells whether turns are captured as training episodes.
 *
 * @return false when SPEAR_TRAINING_CAPTURE is "0", "false", "no" or "off",
 *         whatever its case; true otherwise.
 */

bool chat_settings_training_capture_enabled(void)
{
	settle();

	return training_capture_enabled;
}

/**
 * @brief Gives the store of captured training episodes.
 *
 * @return The store rooted at audit/training-data under the state directory;
 *         NULL when capture is disabled.
 */

struct training_store *chat_settings_training_store(void)
{
	settle();

	return training_store;
}

/**
 * @brief Gives the store of ingested standards.
 *
 * @return The store rooted at SPEAR_STANDARDS_ROOT when set and not empty,
 *         else at standards under the state directory.
 */

struct standard_store *chat_settings_standard_store(void)
{
	settle();

	return standard_store;
}

/**
 * @brief Gives the operator's control over the standards store.
 *
 * @return The operator bound to chat_settings_standard_store().
 */

struct standard_operator *chat_settings_standard_operator(void)
{
	settle();

	return standard_operator;
}

/**
 * @brief Gives the service behind the standard tools the model calls.
 *
 * @return The service bound to chat_settings_standard_store().
 */

struct standard_tool_service *chat_settings_standard_tool_service(void)
{
	settle();

	return standard_tool_service;
}
