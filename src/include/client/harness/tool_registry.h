/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provider-neutral declarations and deterministic registration for tools.
 *
 * A struct tool_spec says what a tool is called, what it takes and what it
 * may do; a struct tool_registry holds the specs of a session with the
 * handlers that run them, by name and by toolset.
 */

#ifndef HARNESS_TOOL_REGISTRY_H
#define HARNESS_TOOL_REGISTRY_H

#include <common/sp.h>

struct tool_definition;
struct tool_execution_context;
struct tool_handler_result;

/**
 * @brief What kind of thing a tool does.
 */

enum tool_category {
	TOOL_CATEGORY_COMMAND,
	TOOL_CATEGORY_FILE_READ,
	TOOL_CATEGORY_FILE_WRITE,
	TOOL_CATEGORY_RETRIEVAL,
	TOOL_CATEGORY_MEMORY,
	TOOL_CATEGORY_WEB,
	TOOL_CATEGORY_OTHER,
};

/**
 * @brief The category's value: "command", "file_read", "file_write",
 *        "retrieval", "memory", "web" or "other".
 *
 * @param category  Category to name.
 * @return A static string.
 */

const char *tool_category_str(enum tool_category category);

/**
 * @brief Reads a category from its value.
 *
 * @param value     Text to read; NULL matches nothing.
 * @param category  Receives the category when the text names one.
 * @return false when the text names none, and then *category is untouched.
 */

bool tool_category_parse(const char *value, enum tool_category *category);

/**
 * @brief Whether a tool changes anything.
 */

enum tool_mutability {
	TOOL_MUTABILITY_READ_ONLY,
	TOOL_MUTABILITY_MUTATING,
	TOOL_MUTABILITY_CONDITIONAL,
};

/**
 * @brief The mutability's value: "read_only", "mutating" or "conditional".
 *
 * @param mutability  Mutability to name.
 * @return A static string.
 */

const char *tool_mutability_str(enum tool_mutability mutability);

/**
 * @brief Reads a mutability from its value.
 *
 * @param value       Text to read; NULL matches nothing.
 * @param mutability  Receives the mutability when the text names one.
 * @return false when the text names none, and then *mutability is untouched.
 */

bool tool_mutability_parse(const char *value, enum tool_mutability *mutability);

/** @brief Default of tool_result_policy.model_context_chars. */

#define TOOL_RESULT_POLICY_MODEL_CONTEXT_CHARS 6000

/** @brief Default of tool_result_policy.store_large_results. */

#define TOOL_RESULT_POLICY_STORE_LARGE_RESULTS true

/** @brief Default of tool_result_policy.preview_chars. */

#define TOOL_RESULT_POLICY_PREVIEW_CHARS 2000

/**
 * @brief How much of a tool's result the model is shown.
 *
 * Immutable once built. Sizes are in code points.
 */

struct tool_result_policy {
	int64_t model_context_chars; /**< Largest result shown whole. */
	bool store_large_results;    /**< Keep a larger result whole in the result store. */
	int64_t preview_chars;       /**< What is shown of a result that is cut. */
};

/**
 * @brief Builds a result policy and checks its limits.
 *
 * The TOOL_RESULT_POLICY_* macros give the value each field takes by default.
 *
 * @param model_context_chars  Largest result shown whole.
 * @param store_large_results  Whether a larger result goes to the result store.
 * @param preview_chars        Size of the preview of a cut result.
 * @return The policy; NULL with a pending error when it is refused.
 * @exception ValueError when a limit is below 1, or when the preview is larger
 *            than the context limit.
 */

struct tool_result_policy *tool_result_policy_new(int64_t model_context_chars,
						  bool store_large_results,
						  int64_t preview_chars);

/**
 * @brief Gives the execution modes a spec may name: "safe", "ask" and "auto".
 *
 * They are the values of enum execution_mode, spelled here so that the
 * registry does not depend on the command runtime.
 *
 * @return The shared set: do not modify it.
 */

const struct sp_set *tool_registry_valid_execution_modes(void);

/**
 * @brief The declaration of one tool.
 *
 * Immutable once built: tool_spec_new() is the only way to get a valid one.
 */

struct tool_spec {
	const char *name;        /**< A simple name, or one dotted namespace level. */
	const char *description; /**< What tells the model when to use the tool. */
	sp_val *input_schema;    /**< Object schema of the arguments, a dict. */
	enum tool_category category;
	enum tool_mutability mutability;
	struct sp_strv *required_capabilities; /**< Never NULL. */

	/**
	 * Modes the tool works in, among tool_registry_valid_execution_modes().
	 * Empty means unrestricted. Never NULL.
	 */

	struct sp_strv *execution_modes;
	struct tool_result_policy *result_policy; /**< Never NULL. */
	struct sp_set *roles;                     /**< Roles that may call it; never empty. */
	bool model_visible;                       /**< Offered to the model. */
	const char *handler_key;                  /**< NULL when the spec names none. */

	/**
	 * Registry namespace for distinct execution views; "default" unless
	 * stated. Never shown to the model.
	 */

	const char *toolset;
};

/**
 * @brief The optional fields of a tool spec.
 *
 * A zeroed structure is the defaults: the default result policy, the role
 * "main" alone, visible to the model, no handler key, the "default" toolset.
 */

struct tool_spec_opts {
	const struct tool_result_policy *result_policy; /**< NULL: the default policy. */
	const struct sp_set *roles;                     /**< Copied; NULL: {"main"}. */
	bool model_hidden;                              /**< Sets model_visible to false. */
	const char *handler_key;                        /**< NULL: none. */
	const char *toolset;                            /**< NULL: "default". */
};

/**
 * @brief Builds a tool spec and checks everything the router will rely on.
 *
 * The name must be accepted by every backend, the description must say
 * something, and the schema must stay inside the subset every provider
 * accepts: an object schema whose properties are named schemas of type
 * string, integer, number, boolean, array or object, and whose required
 * names are all declared. A mutating tool states its modes, and "safe" is
 * never one of them.
 *
 * @param name                   Tool name.
 * @param description            Model-facing description.
 * @param input_schema           Object schema of the arguments, kept by reference.
 * @param category               Category; TOOL_CATEGORY_OTHER unless stated.
 * @param mutability             Mutability; TOOL_MUTABILITY_READ_ONLY unless stated.
 * @param required_capabilities  Copied; NULL for none.
 * @param execution_modes        Copied; NULL for none, which is unrestricted.
 * @param opts                   Optional fields; NULL for the defaults.
 * @return The spec; NULL with a pending error when it is refused.
 * @exception ValueError when the name is not a simple or one-level dotted
 *            name, the description is blank, the schema is outside the
 *            accepted subset, the roles are empty, the toolset is not a
 *            lower-case identifier, a mode is unknown, or a mutating tool
 *            declares no mode or declares "safe".
 */

struct tool_spec *tool_spec_new(const char *name, const char *description, sp_val *input_schema,
				enum tool_category category, enum tool_mutability mutability,
				const struct sp_strv *required_capabilities,
				const struct sp_strv *execution_modes,
				const struct tool_spec_opts *opts);

/**
 * @brief Runs one registered tool.
 *
 * @param ctx        The pointer registered with the handler.
 * @param context    Execution context of the call, with its action id set.
 * @param arguments  The call's arguments, a dict already checked against the
 *                   tool's schema.
 * @return The result; NULL with a pending error when the tool failed, which
 *         the router turns into a failed result the model can read.
 */

typedef struct tool_handler_result *(*tool_registry_handler_fn)(
	void *ctx, struct tool_execution_context *context, const sp_val *arguments);

/**
 * @brief An explicitly owned registry; registration order never affects output.
 *
 * Entries are keyed by tool name and toolset. The content is private to the
 * registry.
 */

struct tool_registry;

/**
 * @brief Builds an empty registry.
 *
 * @return The registry.
 */

struct tool_registry *tool_registry_new(void);

/**
 * @brief Registers a spec with the handler that runs it.
 *
 * A command may register without a handler: it is then dispatched through
 * the caller's execution boundary. A command with a handler runs through it,
 * like every other category.
 *
 * @param self         Registry.
 * @param spec         Declaration of the tool.
 * @param handler      Handler; NULL only for a command.
 * @param handler_ctx  Passed to @p handler.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the name is already registered in that toolset,
 *            or when a tool that is not a command has no handler.
 */

int tool_registry_register(struct tool_registry *self, struct tool_spec *spec,
			   tool_registry_handler_fn handler, void *handler_ctx);

/**
 * @brief Looks a spec up.
 *
 * @param self     Registry.
 * @param name     Tool name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return The spec; NULL with a pending error when there is none.
 * @exception KeyError when no such tool is registered in that toolset.
 */

struct tool_spec *tool_registry_get(const struct tool_registry *self, const char *name,
				    const char *toolset);

/**
 * @brief Looks a tool's handler up.
 *
 * @param self         Registry.
 * @param name         Tool name.
 * @param toolset      Registry namespace; NULL reads as "default".
 * @param handler      Receives the handler, or NULL for a command registered
 *                     without one.
 * @param handler_ctx  Receives the pointer to pass to the handler; may be NULL
 *                     when not wanted.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when no such tool is registered in that toolset.
 */

int tool_registry_handler(const struct tool_registry *self, const char *name, const char *toolset,
			  tool_registry_handler_fn *handler, void **handler_ctx);

/**
 * @brief The filters of tool_registry_list_specs(); a zeroed structure keeps
 *        every spec of the "default" toolset.
 */

struct tool_registry_list_specs_opts {
	const char *role;            /**< Keep what this role may call; NULL: any role. */
	const sp_val *model_visible; /**< A bool to keep that visibility; NULL: either. */
	const struct sp_set *names;  /**< Keep the tools named here; NULL: any name. */
	const char *toolset;         /**< Registry namespace; NULL: "default". */
};

/**
 * @brief Lists the registered specs matching every filter given.
 *
 * @param self  Registry.
 * @param opts  Filters; NULL keeps every spec of the "default" toolset.
 * @return A vector of struct tool_spec *, in registration order.
 */

struct sp_vec *tool_registry_list_specs(const struct tool_registry *self,
					const struct tool_registry_list_specs_opts *opts);

/**
 * @brief Gives the model-visible tools of a role, in canonical form.
 *
 * @param self     Registry.
 * @param role     Role the tools are for; NULL reads as "main".
 * @param names    Keep the tools named here; NULL keeps every name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return A vector of struct tool_definition *, in registration order, each
 *         with its own copy of the schema dict.
 */

struct sp_vec *tool_registry_definitions_for_model(const struct tool_registry *self,
						   const char *role,
						   const struct sp_set *names,
						   const char *toolset);

/**
 * @brief Gives the same tools as chat-completion function declarations.
 *
 * @param self     Registry.
 * @param role     Role the tools are for; NULL reads as "main".
 * @param names    Keep the tools named here; NULL keeps every name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return A list of {"type": "function", "function": {"name", "description",
 *         "parameters"}} dicts.
 */

sp_val *tool_registry_openai_definitions_for_model(const struct tool_registry *self,
						    const char *role,
						    const struct sp_set *names,
						    const char *toolset);

/**
 * @brief Gives the coding loop's file and command vocabulary.
 *
 * "read_file", "search_files", "patch" and "terminal": exposed only by the
 * coding toolset, and left out of every other view.
 *
 * @return The shared list: do not modify it.
 */

const struct sp_strv *tool_registry_coding_tool_names(void);

/**
 * @brief Gives the tools that run a shell command: "bash" and "terminal".
 *
 * Whatever the model calls it, a command is a command to every check that
 * reads one.
 *
 * @return The shared set: do not modify it.
 */

const struct sp_set *tool_registry_command_tools(void);

/**
 * @brief Loads the coding tools' model-facing schemas.
 *
 * Kept as data (agent/tool_schemas.json) so that the difference from the
 * upstream schemas stays a reviewable list of edits. Entries whose name
 * starts with an underscore are annotations and are left out.
 *
 * @return A dict from tool name to {"description", "parameters"}; NULL with a
 *         pending error.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when it is not valid JSON.
 */

sp_val *tool_registry_coding_schemas(void);

/**
 * @brief Declares the coding view, isolated from the same-name native contracts.
 *
 * read_file, search_files, patch and terminal come from the schema file.
 * write_file, delete_file, search_internet and fetch_url keep their native
 * validation schema and are declared again in the "coding" toolset. All of
 * them take a result policy above the caps the coding tools apply themselves.
 *
 * @return A vector of struct tool_spec *; NULL with a pending error.
 * @exception OSError when the schema file cannot be read.
 * @exception JSONDecodeError when it is not valid JSON.
 * @exception KeyError when it lacks one of the four tools.
 * @exception ValueError when one of its entries makes an invalid spec.
 */

struct sp_vec *tool_registry_coding_tool_specs(void);

/**
 * @brief Declares the production tool set, independently of provider syntax.
 *
 * In order: bash, edit_file, write_file, append_file, delete_file, remember,
 * plan_change, search_corpus, search_internet, fetch_url, gitlab_mr_status
 * and gitlab_mr_merge.
 *
 * @return A new vector of struct tool_spec *; NULL with a pending error.
 */

struct sp_vec *tool_registry_native_tool_specs(void);

#endif
