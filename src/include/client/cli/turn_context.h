/* SPDX-License-Identifier: Apache-2.0 */
/* What a turn is told besides the conversation: rules, selected context. */

#ifndef CLI_TURN_CONTEXT_H
#define CLI_TURN_CONTEXT_H

#include <common/sp.h>

struct working_state;
struct workspace_context;
struct project_commands;
struct trace_emitter;
struct registry;
struct deterministic_context_selector;

/**
 * @brief The writing rule every corpus's system context carries.
 *
 * A restricted answer that names what it left out, to explain or to claim
 * compliance, has stopped honouring the restriction. An item of its own and
 * not a tail on a domain prompt, because a corpus prompt and the generic one
 * are mutually exclusive.
 */

#define TURN_CONTEXT_ANSWER_SCOPE_RULE                                                  \
	"\n\n### Answer scope\n\n"                                                      \
	"When the user explicitly restricts the answer to relevant items, omit "        \
	"excluded items entirely. Do not name them to explain their exclusion or "      \
	"to claim compliance with the restriction. When the user does ask for a "       \
	"comparison, or asks why something was excluded, answer that fully: the "       \
	"rule is about mentions nobody asked for, not about questions that were.\n"

/**
 * @brief Name of the rules file a tree may carry for its own corpus.
 */

#define TURN_CONTEXT_CORPUS_RULES_FILE ".edgem-rules.md"

/**
 * @brief Number of skills one turn is shown at most.
 *
 * A bound, not a relevance cut: every skill the workspace's scope admits is
 * offered, in library order, up to this many.
 */

#define TURN_CONTEXT_MAX_SKILLS 8

/**
 * @brief The prompt fragments turn_context_build_task_context_items() collects.
 *
 * A fragment that is NULL or "" yields no item.
 */

struct turn_context_build_task_context_items_opts {
	const char *system_instructions;     /**< Base instructions of the harness. */
	const char *system_source;           /**< Where those instructions come from. */
	const char *global_rules;            /**< Standing rules of the harness. */
	const char *project_rules;           /**< Rules scoped to the project. */
	const char *tool_guide;              /**< Current instructions on tool use. */
	const char *tool_guide_source;       /**< Where the tool guide comes from. */
	const char *memories;                /**< Durable project knowledge. */
	const char *skills;                  /**< Learned procedures relevant to the task. */
	const char *working_directory;       /**< Note on the workspace and sandbox paths. */
	struct working_state *working_state; /**< State of the task being run. */
	const char *retrieval;               /**< Context retrieved for the objective. */
	const char *retrieval_source;        /**< Where the retrieval comes from. */
	const char *task_focus;              /**< Operator's advisory focus; NULL for none. */
};

/**
 * @brief What turn_context_select_turn_context() decides from.
 */

struct turn_context_select_turn_context_opts {
	const char *user_input;        /**< The operator's request. */
	const char *turn_scope;        /**< Scope of the turn, an answer-scope name. */
	const sp_val *binding;         /**< The turn's standard binding, a dict; None if unbound. */
	bool write;                    /**< The request asks for a change. */
	const sp_val *project_spec;    /**< The project's registry entry, a dict. */
	struct project_commands *project_commands; /**< Its build and test commands. */
	const char *history_text;      /**< The conversation carried into the turn, joined. */
	const char *memories;          /**< Remembered notes, rendered. */
	const struct sp_vec *skills;   /**< struct knowledge_commands_library_skill *. */
	const char *retrieval;         /**< Retrieved corpus context, rendered. */
	const char *system_instructions; /**< Base instructions of the harness. */
	const char *system_source;     /**< Where those instructions come from. */
	const char *tool_guide;        /**< Current instructions on tool use. */
	const char *working_directory; /**< Note on the workspace and sandbox paths. */
	const char *task_id;           /**< Task the turn runs as; NULL reads as "". */
	const char *session_id;        /**< Session of the turn; NULL when not known. */
	struct trace_emitter *trace;   /**< Where decisions are traced; NULL traces nothing. */
};

/**
 * @brief What turn_context_select_turn_context() decided.
 *
 * `rendered` maps each phase to a dict with the str keys "global_rules",
 * "project_rules", "memories", "skills", "retrieval", "knowledge",
 * "coding_context" and "capabilities", and with:
 *
 * - "knowledge_door": the turn's struct workspace_knowledge_door as a
 *   pointer value tagged "workspace_knowledge_door", or None;
 * - "gateway": the phase's struct gateway as a pointer value tagged
 *   "gateway", or None;
 * - "capabilities_unsupported": list of the provider ids admitted to a
 *   phase whose runtime has no gateway; absent otherwise.
 *
 * The chat loop adds "context_items" to a pre-pass phase: a struct sp_vec of
 * struct context_item as a pointer value tagged "sp_vec".
 */

struct turn_context_select_turn_context_result {
	struct workspace_context *workspace; /**< The workspace the turn runs in. */
	struct sp_map *selections; /**< Phase -> struct context_selection *. */
	sp_val *rendered;          /**< Dict: phase -> dict of what the phase renders to. */
};

/**
 * @brief Gives the file of the external capability providers this deployment registers.
 *
 * The deployment's own file, never the repository's: commands, endpoints
 * and server names are not public material.
 *
 * @return SPEAR_CAPABILITIES_FILE when set and not empty, else
 *         capabilities.json under the application directory.
 */

const char *turn_context_capabilities_file(void);

/**
 * @brief Collects the current prompt fragments, with provenance, in render order.
 *
 * @param opts  The fragments.
 * @return The items (struct context_item *): one per fragment that is not
 *         empty, the working state always; NULL with a pending error.
 * @exception ContextError when an item cannot be built.
 */

struct sp_vec *turn_context_build_task_context_items(
	const struct turn_context_build_task_context_items_opts *opts);

/**
 * @brief Appends one rule the user taught, dated, to the set injected everywhere.
 *
 * @param note  The rule; surrounding blanks and leading dashes are dropped.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the learned rules file cannot be written.
 */

int turn_context_save_learned_rule(const char *note);

/**
 * @brief Splits a rule file into where it applies and what it says.
 *
 * A rule file may begin with a header between two "---" lines declaring
 * "scope: corpus <name>[, <name>...]", "scope: path <dir>" or
 * "scope: global". Without a header a rule is global.
 *
 * @param content  Text of the rule file.
 * @param scope    Receives the scope: its kind ("global", "corpus" or
 *                 "path") followed by its values. NULL when a header is
 *                 present but says nothing that can be matched: such a rule
 *                 claims a scope it cannot prove and is injected nowhere.
 * @param body     Receives the rule itself: the content as given without a
 *                 header, else what follows the header, stripped.
 */

void turn_context_rule_scope(const char *content, struct sp_strv **scope, char **body);

/**
 * @brief Gives what a scoped rule is matched against.
 *
 * @param names  Receives the session's own corpus and the corpora it
 *               federates (not the shared ones attached to every session).
 * @param roots  Receives the resolved trees the session runs in.
 */

void turn_context_session_scope(struct sp_set **names, struct sp_set **roots);

/**
 * @brief Tells whether a rule's scope matches this session.
 *
 * @param scope  A scope as turn_context_rule_scope() gives it; NULL matches
 *               nothing.
 * @return true for a global rule, for a corpus rule naming one of the
 *         session's corpora, and for a path rule one of whose directories
 *         holds one of the session's trees.
 */

bool turn_context_rule_applies(const struct sp_strv *scope);

/**
 * @brief Loads the rules that apply to this session.
 *
 * The *.md files of the rules directory in file-name order, each under a
 * "## Rule: <name>" title without its ordering prefix, then the learned
 * rules. Prints a warning when the result exceeds the rules budget.
 *
 * @return The rules, starting with a blank line; "" when there are none;
 *         NULL with a pending error.
 * @exception OSError when a rule file cannot be read.
 */

char *turn_context_load_rules(void);

/**
 * @brief Gives the directory of the shipped orientation maps, one per corpus name.
 *
 * Derived from the rules directory: a deployment that relocates its rules
 * relocates the maps with them.
 *
 * @return "<rules directory>/corpora".
 */

const char *turn_context_shipped_corpus_rules(void);

/**
 * @brief Loads the rules of the session's own corpus.
 *
 * The rules file carried by the tree, looked for where the tools run and at
 * the corpus root; failing both, the shipped map named after the corpus.
 * Host paths into the corpus are rewritten to what the sandbox shows.
 *
 * @return The rules, starting with a blank line; "" when there are none;
 *         NULL with a pending error.
 * @exception OSError when a rules file cannot be read.
 */

char *turn_context_load_corpus_rules(void);

/**
 * @brief Gives the selector that decides which context each runtime is shown.
 *
 * @return The session's selector, shared.
 */

struct deterministic_context_selector *turn_context_context_selector(void);

/**
 * @brief Gives the session's registered capability providers, read once.
 *
 * The first call reads the capabilities file, arranges for the providers to
 * be closed when the program ends and, when a trace is given, records every
 * provider registered and every registration problem.
 *
 * @param trace       Where the registration is traced; NULL traces nothing.
 * @param task_id     Task the events are recorded under; NULL reads as "".
 * @param session_id  Session the events are recorded under; NULL for none.
 * @return The registry; NULL when the deployment registers no provider. A
 *         NULL return is an error only when sp_err() says so.
 */

struct registry *turn_context_capability_registry(struct trace_emitter *trace,
						   const char *task_id, const char *session_id);

/**
 * @brief Selects the context of every phase one turn may run.
 *
 * The turn's own phase and, for a mixed change, the pre-pass and the
 * implementation. Deterministic: no model, no embedder. Every decision is
 * traced and none is shown to the model.
 *
 * @param opts  The turn and the material it may be shown.
 * @return The workspace, the selection of each phase and what each phase
 *         renders to; NULL with a pending error.
 * @exception OSError when a rule file cannot be read.
 * @exception ValueError when SPEAR_MAX_TOKENS is not an integer.
 * @exception Exception what the knowledge store, the capability registry or
 *            a gateway raises.
 */

struct turn_context_select_turn_context_result *
turn_context_select_turn_context(const struct turn_context_select_turn_context_opts *opts);

#endif
