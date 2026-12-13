/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Session settings: flags made environment, and the paths derived from it.
 *
 * Everything here is settled once, before anything of it is read: the
 * settings flags leave the program's arguments for the environment, the
 * paths are derived from the environment and the session's stores are
 * opened on those paths. An explicit flag wins over an inherited variable.
 */

#ifndef CLI_CHAT_SETTINGS_H
#define CLI_CHAT_SETTINGS_H

#include <common/sp.h>

struct audit_logger;
struct trace_emitter;
struct context_engine;
struct result_store;
struct file_session_store;
struct training_store;
struct standard_store;
struct standard_operator;
struct standard_tool_service;

/**
 * @brief Soft limit, in characters, on everything the rules inject.
 *
 * Not a cap: the rules are the one context the model is guaranteed to see,
 * so the harness warns and lets the operator decide instead of dropping one.
 */

#define CHAT_SETTINGS_RULES_BUDGET 8000

/**
 * @brief A settings flag that carries a value.
 */

struct chat_settings_env_option {
	const char *flag;        /**< The flag as typed, "--ctx". */
	const char *variable;    /**< Environment variable its value goes to. */
	const char *description; /**< Its line in the help text. */
};

/**
 * @brief A settings flag that carries no value: presence is the setting.
 */

struct chat_settings_env_switch {
	const char *flag;        /**< The flag as typed, "--trace". */
	const char *variable;    /**< Environment variable it sets. */
	const char *value;       /**< What it sets the variable to. */
	const char *description; /**< Its line in the help text. */
};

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

void chat_settings_init(int argc, char **argv);

/**
 * @brief Gives the program's arguments once the settings flags have left them.
 *
 * This is the list the rest of the client tests its own flags against: the
 * values of the settings flags would otherwise sit in it as bare words.
 *
 * @return The arguments after the program name: sp_app_argv() without its
 *         first item, in a list of its own.
 */

struct sp_strv *chat_settings_argv(void);

/**
 * @brief Gives the settings flags that carry a value.
 *
 * @return The table in declaration order, ended by an entry whose flag is
 *         NULL.
 */

const struct chat_settings_env_option *chat_settings_env_options(void);

/**
 * @brief Gives the settings flags that carry no value.
 *
 * @return The table in declaration order, ended by an entry whose flag is
 *         NULL.
 */

const struct chat_settings_env_switch *chat_settings_env_switches(void);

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

struct sp_strv *chat_settings_apply_env_options(const struct sp_strv *argv);

/**
 * @brief Gives the directory the application ships in.
 *
 * Code, rules, skills, the index and the configuration files are anchored
 * here, so that moving the tree costs nothing.
 *
 * @return The application directory, without a trailing slash.
 */

const char *chat_settings_app_dir(void);

/**
 * @brief Gives the directory that holds the application directory.
 *
 * @return The parent of chat_settings_app_dir().
 */

const char *chat_settings_root_dir(void);

/**
 * @brief Gives the endpoint the model is reached at.
 *
 * @return SPEAR_API_BASE when set, else "http://127.0.0.1:8080/v1".
 */

const char *chat_settings_llama_server_url(void);

/**
 * @brief Gives the directory of the retrieval index the session writes.
 *
 * @return SPEAR_DB_PATH when set; a temporary one in a test run; the state
 *         directory's own when an image ships its index
 *         (SPEAR_SHIPPED_DB_PATH); else the application directory's.
 */

const char *chat_settings_db_path(void);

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

char *chat_settings_resource_dir(const char *env_var, const char *name);

/**
 * @brief Gives the directory of the shipped rules.
 *
 * @return SPEAR_RULES_DIR when set and not empty, else rules.d under the
 *         application directory.
 */

const char *chat_settings_rules_dir(void);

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

const char *chat_settings_state_dir(void);

/**
 * @brief Gives the index an image ships, read after the session's own.
 *
 * @return SPEAR_SHIPPED_DB_PATH, "" when unset.
 */

const char *chat_settings_shipped_db_path(void);

/**
 * @brief Gives the index a project ships.
 *
 * @return SPEAR_PROJECT_DB_PATH, "" when unset.
 */

const char *chat_settings_project_db_path(void);

/**
 * @brief Gives the file of the rules the user taught.
 *
 * Under the state directory and not beside the shipped rules, which live in
 * the image. Loaded after them, so a later line can qualify an earlier one.
 *
 * @return Path of rules-learned.md.
 */

const char *chat_settings_learned_rules_file(void);

/**
 * @brief Gives the session's audit trail of tool actions.
 *
 * @return The logger writing audit/tool-actions.jsonl under the state
 *         directory.
 */

struct audit_logger *chat_settings_audit_logger(void);

/**
 * @brief Gives the session's runtime trace.
 *
 * @return The emitter; it records to audit/runtime-trace.jsonl under the
 *         state directory when tracing is on, and nowhere otherwise.
 */

struct trace_emitter *chat_settings_trace(void);

/**
 * @brief Gives the engine that composes every model request of the session.
 *
 * @return The context engine.
 */

struct context_engine *chat_settings_context_engine(void);

/**
 * @brief Gives the store of tool results a later turn may read again.
 *
 * @return The store rooted at audit/tool-results under the state directory.
 */

struct result_store *chat_settings_result_store(void);

/**
 * @brief Gives the store of session records.
 *
 * @return The store rooted at audit/sessions under the state directory.
 */

struct file_session_store *chat_settings_session_store(void);

/**
 * @brief Gives the directory of the file checkpoints an undo restores from.
 *
 * @return audit/checkpoints under the state directory.
 */

const char *chat_settings_checkpoint_root(void);

/**
 * @brief Tells whether turns are captured as training episodes.
 *
 * @return false when SPEAR_TRAINING_CAPTURE is "0", "false", "no" or "off",
 *         whatever its case; true otherwise.
 */

bool chat_settings_training_capture_enabled(void);

/**
 * @brief Gives the store of captured training episodes.
 *
 * @return The store rooted at audit/training-data under the state directory;
 *         NULL when capture is disabled.
 */

struct training_store *chat_settings_training_store(void);

/**
 * @brief Gives the store of ingested standards.
 *
 * @return The store rooted at SPEAR_STANDARDS_ROOT when set and not empty,
 *         else at standards under the state directory.
 */

struct standard_store *chat_settings_standard_store(void);

/**
 * @brief Gives the operator's control over the standards store.
 *
 * @return The operator bound to chat_settings_standard_store().
 */

struct standard_operator *chat_settings_standard_operator(void);

/**
 * @brief Gives the service behind the standard tools the model calls.
 *
 * @return The service bound to chat_settings_standard_store().
 */

struct standard_tool_service *chat_settings_standard_tool_service(void);

#endif
