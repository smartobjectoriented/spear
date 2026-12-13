/* SPDX-License-Identifier: Apache-2.0 */
/* What a turn is told besides the conversation: rules, selected context. */

#include <client/cli/turn_context.h>

#include <math.h>
#include <stdlib.h>

#include <client/agent/loop.h>
#include <client/agent/prompt.h>
#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/knowledge_commands.h>
#include <client/cli/model_io.h>
#include <client/cli/session_workspace.h>
#include <client/cli/terminal_ui.h>
#include <client/context/context_engine.h>
#include <client/context/context_selection.h>
#include <client/context/context_sources.h>
#include <client/context/workspace_context.h>
#include <client/harness/capabilities.h>
#include <client/harness/capability_gateway.h>
#include <client/harness/mcp/mcp_provider.h>
#include <client/harness/runtime_status.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/state/tracing.h>
#include <client/state/workspace_knowledge.h>
#include <client/task/classification/answer_scope.h>

#define C_DIM TERMINAL_UI_C_DIM
#define C_RST TERMINAL_UI_C_RST
#define C_WARN TERMINAL_UI_C_WARN

/**
 * @brief Gives the file of the external capability providers this deployment registers.
 *
 * The deployment's own file, never the repository's: commands, endpoints
 * and server names are not public material.
 *
 * @return SPEAR_CAPABILITIES_FILE when set and not empty, else
 *         capabilities.json under the application directory.
 */

const char *turn_context_capabilities_file(void)
{
	static const char *capabilities_file;
	const char *value;

	if (!capabilities_file) {
		value = sp_env_get("SPEAR_CAPABILITIES_FILE", NULL);
		capabilities_file = !sp_empty(value) ? value :
				    sp_fmt("%s/capabilities.json", chat_settings_app_dir());
	}

	return capabilities_file;
}

/**
 * @brief Appends one context item to a list, once it has been checked.
 *
 * @param items  The list.
 * @param item   The item.
 * @return 0, or -1 with ContextError pending when the item is invalid.
 */

static int push_item(struct sp_vec *items, struct context_item *item)
{
	if (context_item_validate(item) < 0)
		return -1;

	sp_vec_push(items, item);

	return 0;
}

/**
 * @brief Collects the current prompt fragments, with provenance, in render order.
 *
 * @param opts  The fragments.
 * @return The items (struct context_item *): one per fragment that is not
 *         empty, the working state always; NULL with a pending error.
 * @exception ContextError when an item cannot be built.
 */

struct sp_vec *turn_context_build_task_context_items(
	const struct turn_context_build_task_context_items_opts *opts)
{
	struct spec {
		const char *item_id;
		enum context_layer layer;
		const char *source;
		const char *content;
		int64_t priority;
		bool protected_;
		enum freshness freshness;
		const char *reason;
	} specs[] = {
		{ "system:instructions", CONTEXT_LAYER_SYSTEM_RULES, opts->system_source,
		  opts->system_instructions, 100, true, FRESHNESS_CURRENT,
		  "base harness instructions" },
		{ "system:global-rules", CONTEXT_LAYER_SYSTEM_RULES, "rules.d", opts->global_rules,
		  100, true, FRESHNESS_CURRENT, "standing harness rules" },
		{ "project:rules", CONTEXT_LAYER_PROJECT_RULES, TURN_CONTEXT_CORPUS_RULES_FILE,
		  opts->project_rules, 100, true, FRESHNESS_CURRENT, "project-scoped rules" },
		{ "system:tool-guide", CONTEXT_LAYER_SYSTEM_RULES, opts->tool_guide_source,
		  opts->tool_guide, 100, true, FRESHNESS_CURRENT,
		  "current tool-use instructions" },

		/*
		 * Its own item and not a tail on the instructions above: under
		 * real pressure a protected item is truncated from the end, and
		 * a rule appended to the longest block would go first.
		 */

		{ "system:answer-scope", CONTEXT_LAYER_SYSTEM_RULES, "built_in_answer_scope",
		  TURN_CONTEXT_ANSWER_SCOPE_RULE, 100, true, FRESHNESS_CURRENT,
		  "how an explicitly restricted answer is written" },
		{ "memory:project", CONTEXT_LAYER_DURABLE_MEMORY,
		  session_workspace_memories_file(), opts->memories, 75, false, FRESHNESS_RECENT,
		  "durable project knowledge" },
		{ "retrieval:skills", CONTEXT_LAYER_RETRIEVED_CONTEXT, "skill_library", opts->skills,
		  65, false, FRESHNESS_CURRENT, "task-relevant learned procedure" },
		{ "project:working-directory", CONTEXT_LAYER_PROJECT_RULES, "workspace_runtime",
		  opts->working_directory, 100, true, FRESHNESS_CURRENT,
		  "actual workspace and sandbox paths" },
	};
	struct sp_vec *items = sp_vec_new();
	struct context_item *item;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(specs); i++) {
		if (sp_empty(specs[i].content))
			continue;

		item = context_item_new();
		item->item_id = specs[i].item_id;
		item->layer = specs[i].layer;
		item->source = specs[i].source;
		item->content = specs[i].content;
		item->priority = specs[i].priority;
		item->protected_ = specs[i].protected_;
		item->freshness = specs[i].freshness;
		item->inclusion_reason = specs[i].reason;
		item->truncatable = !sp_streq(specs[i].item_id, "system:answer-scope");

		if (push_item(items, item) < 0)
			return NULL;
	}

	if (!sp_empty(opts->task_focus)) {
		item = context_item_new();
		item->item_id = "task:operator-focus";
		item->layer = CONTEXT_LAYER_TASK_WORKING_STATE;
		item->source = "operator_task_focus";
		item->content = opts->task_focus;
		item->priority = 100;
		item->protected_ = true;
		item->freshness = FRESHNESS_CURRENT;
		item->inclusion_reason = "operator's current objective and advisory focus";

		if (push_item(items, item) < 0)
			return NULL;
	}

	item = context_engine_working_state_context_item(opts->working_state);

	if (!item)
		return NULL;

	sp_vec_push(items, item);

	if (!sp_empty(opts->retrieval)) {
		item = context_item_new();
		item->item_id = "retrieval:task";
		item->layer = CONTEXT_LAYER_RETRIEVED_CONTEXT;
		item->source = opts->retrieval_source;
		item->content = opts->retrieval;
		item->priority = 50;
		item->freshness = FRESHNESS_CURRENT;
		item->protected_ = false;
		item->inclusion_reason = "retrieved for current objective";

		if (push_item(items, item) < 0)
			return NULL;
	}

	return items;
}

/**
 * @brief Appends one rule the user taught, dated, to the set injected everywhere.
 *
 * @param note  The rule; surrounding blanks and leading dashes are dropped.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the learned rules file cannot be written.
 */

int turn_context_save_learned_rule(const char *note)
{
	const char *path = chat_settings_learned_rules_file();
	char *line = sp_strip(sp_lstrip_chars(sp_strip(note), "-"));
	char *date = sp_time_strftime("%Y-%m-%d", sp_time_now(), true);

	if (!date)
		return -1;

	if (sp_fs_makedirs(sp_or(sp_path_dirname(path), "."), 0777, true) < 0)
		return -1;

	return sp_fs_append_text(path, sp_fmt("- %s  (%s)\n", line, date));
}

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

void turn_context_rule_scope(const char *content, struct sp_strv **scope, char **body)
{
	struct sp_match *match = sp_re_match_p("\\A---\\s*\\n(.*?)\\n---\\s*(?:\\n|\\Z)", SP_RE_S,
					       content);
	struct sp_match *found;
	struct sp_strv *values;
	struct sp_strv *split;
	char *kind, *value;
	size_t i;

	if (!match) {
		*scope = sp_strv_of("global", NULL);
		*body = sp_strdup(sp_or(content, ""));

		return;
	}

	*body = sp_strip(content + sp_match_end(match, 0));
	found = sp_re_search_p("^scope:\\s*(.+)$", SP_RE_M, sp_match_group(match, 1));

	if (!found) {
		*scope = NULL;

		return;
	}

	sp_partition(sp_strip(sp_match_group(found, 1)), " ", &kind, &value);
	split = sp_re_split_p("[,\\s]+", 0, sp_strip(value), 0);
	values = sp_strv_new();

	for (i = 0; split && i < split->len; i++) {
		if (split->items[i][0])
			sp_strv_push(values, split->items[i]);
	}

	if (sp_streq(kind, "global") && !values->len) {
		*scope = sp_strv_of("global", NULL);

		return;
	}

	if ((sp_streq(kind, "corpus") || sp_streq(kind, "path")) && values->len) {
		*scope = sp_strv_of(kind, NULL);
		sp_strv_extend(*scope, values);

		return;
	}

	*scope = NULL;
}

/**
 * @brief Gives what a scoped rule is matched against.
 *
 * @param names  Receives the session's own corpus and the corpora it
 *               federates (not the shared ones attached to every session).
 * @param roots  Receives the resolved trees the session runs in.
 */

void turn_context_session_scope(struct sp_set **names, struct sp_set **roots)
{
	const char *project = session_workspace_project();
	const char *tree_roots[2] = {
		session_workspace_project_root(), session_workspace_corpus_root(),
	};
	sp_val *corpora = spv_get(session_workspace_project_spec(), "corpora");
	sp_val *name;
	size_t i;

	*names = sp_set_new();

	if (!sp_empty(project))
		sp_set_add(*names, project);

	if (!sp_empty(project) && sp_startswith(project, "workspace:"))
		sp_set_add(*names, strchr(project, ':') + 1);

	SPV_LIST_FOREACH(corpora, name)
		sp_set_add(*names, spv_str_or(name, ""));

	*roots = sp_set_new();

	for (i = 0; i < SP_ARRAY_LEN(tree_roots); i++) {
		if (!sp_empty(tree_roots[i]))
			sp_set_add(*roots, sp_path_realpath(tree_roots[i]));
	}
}

/**
 * @brief Tells whether a rule's scope matches this session.
 *
 * @param scope  A scope as turn_context_rule_scope() gives it; NULL matches
 *               nothing.
 * @return true for a global rule, for a corpus rule naming one of the
 *         session's corpora, and for a path rule one of whose directories
 *         holds one of the session's trees.
 */

bool turn_context_rule_applies(const struct sp_strv *scope)
{
	struct sp_set *names, *roots;
	struct sp_strv *members;
	size_t i, j;

	if (!scope)
		return false;

	if (sp_streq(scope->items[0], "global"))
		return true;

	turn_context_session_scope(&names, &roots);

	if (sp_streq(scope->items[0], "corpus")) {
		for (i = 1; i < scope->len; i++) {
			if (sp_set_has(names, scope->items[i]))
				return true;
		}

		return false;
	}

	members = sp_set_items(roots);

	for (i = 1; i < scope->len; i++) {
		char *base = sp_path_realpath(sp_path_expanduser(scope->items[i]));
		char *under = sp_cat(sp_rstrip_chars(base, "/"), "/", NULL);

		for (j = 0; j < members->len; j++) {
			if (sp_streq(members->items[j], base) ||
			    sp_startswith(members->items[j], under))
				return true;
		}
	}

	return false;
}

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

char *turn_context_load_rules(void)
{
	const char *rules_dir = chat_settings_rules_dir();
	const char *learned_file = chat_settings_learned_rules_file();
	struct sp_strv *parts = sp_strv_new();
	struct sp_strv *names;
	char *rules;
	size_t i;

	if (!sp_fs_is_dir(rules_dir))
		return sp_strdup("");

	names = sp_fs_listdir(rules_dir);

	if (!names)
		return NULL;

	sp_strv_sort(names);

	for (i = 0; i < names->len; i++) {
		const char *fname = names->items[i];
		struct sp_strv *scope;
		char *text, *content, *title, *ext;

		if (!sp_endswith(fname, ".md"))
			continue;

		text = sp_fs_read_text(sp_path_join(rules_dir, fname, NULL));

		if (!text)
			return NULL;

		turn_context_rule_scope(sp_strip(text), &scope, &content);

		if (sp_empty(content) || !turn_context_rule_applies(scope))
			continue;

		sp_path_splitext(fname, &title, &ext);

		/* The NN- ordering prefix is not part of the title the model sees. */

		title = sp_re_sub_p("^\\d+-", 0, "", title, 0);
		sp_strv_push(parts, sp_fmt("## Rule: %s\n\n%s", title, content));
	}

	if (sp_fs_is_file(learned_file)) {
		char *learned = sp_fs_read_text(learned_file);

		if (!learned)
			return NULL;

		learned = sp_strip(learned);

		if (learned[0])
			sp_strv_push(parts, sp_fmt("## Rule: learned\n\n%s", learned));
	}

	if (!parts->len)
		return sp_strdup("");

	rules = sp_cat("\n\n", sp_join("\n\n", parts), NULL);

	if (sp_cplen(rules) > CHAT_SETTINGS_RULES_BUDGET)
		sp_print("%srules.d/: %zu chars injected on every request "
			 "— consider trimming (>%d)%s",
			 C_WARN, sp_cplen(rules), CHAT_SETTINGS_RULES_BUDGET, C_RST);

	return rules;
}

/**
 * @brief Rewrites host paths in corpus rules to what the sandbox's shell sees.
 *
 * A hand-written rules file spells paths the way a human types them, but
 * commands run in the sandbox, where the corpus root is mounted elsewhere.
 * Only the corpus root prefix is rewritten, in its absolute and "~" forms;
 * nothing is when the tree is mounted at its own path.
 *
 * @param text  The rules.
 * @param root  The tree they describe.
 * @return The rules with the root's paths rewritten.
 */

static char *to_sandbox_paths(const char *text, const char *root)
{
	const char *mount = session_workspace_sandbox_mount();
	const char *home = sp_path_expanduser("~");
	const char *prefixes[2] = { sp_path_realpath(sp_or(root, "")), sp_or(root, "") };
	char *result = sp_strdup(sp_or(text, ""));
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(prefixes); i++) {
		const char *prefix = prefixes[i];

		if (sp_empty(prefix) || sp_streq(prefix, mount))
			continue;

		result = sp_replace(result, prefix, mount);

		if (sp_startswith(prefix, home))
			result = sp_replace(result, sp_cat("~", prefix + strlen(home), NULL), mount);
	}

	return result;
}

/**
 * @brief Gives the directory of the shipped orientation maps, one per corpus name.
 *
 * Derived from the rules directory: a deployment that relocates its rules
 * relocates the maps with them.
 *
 * @return "<rules directory>/corpora".
 */

const char *turn_context_shipped_corpus_rules(void)
{
	static const char *shipped;

	if (!shipped)
		shipped = sp_fmt("%s/corpora", chat_settings_rules_dir());

	return shipped;
}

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

char *turn_context_load_corpus_rules(void)
{
	const char *project = sp_or(session_workspace_project(), "");
	const char *corpus_root = session_workspace_corpus_root();
	const char *roots[2] = { session_workspace_project_root(), corpus_root };
	struct sp_set *seen = sp_set_new();
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(roots); i++) {
		const char *root = sp_or(roots[i], "");
		char *rp = sp_path_realpath(sp_path_join(root, TURN_CONTEXT_CORPUS_RULES_FILE,
							 NULL));
		char *content;

		if (sp_set_has(seen, rp) || !sp_fs_is_file(rp))
			continue;

		sp_set_add(seen, rp);
		content = sp_fs_read_text(rp);

		if (!content)
			return NULL;

		content = sp_strip(content);

		if (content[0])
			sp_strv_push(parts, sp_fmt("## Rule: corpus (%s)\n\n%s",
						   sp_path_basename(root),
						   to_sandbox_paths(content, root)));
	}

	if (!parts->len) {
		/*
		 * Reached only when the tree carries nothing: a tree with its
		 * own map is never overridden by ours. An umbrella session,
		 * "workspace:<dir>", also tries the map named after its tree.
		 */

		struct sp_strv *candidates = sp_strv_of(project, NULL);
		const char *shipped = NULL;

		if (sp_startswith(project, "workspace:"))
			sp_strv_push(candidates, strchr(project, ':') + 1);

		for (i = 0; i < candidates->len && !shipped; i++) {
			char *path = sp_path_join(turn_context_shipped_corpus_rules(),
						  sp_fmt("%s.md", candidates->items[i]), NULL);

			if (sp_fs_is_file(path))
				shipped = path;
		}

		if (!shipped)
			shipped = sp_path_join(turn_context_shipped_corpus_rules(),
					       sp_fmt("%s.md", project), NULL);

		if (sp_fs_is_file(shipped)) {
			char *content = sp_fs_read_text(shipped);

			if (!content)
				return NULL;

			content = sp_strip(content);

			if (content[0])
				sp_strv_push(parts,
					     sp_fmt("## Rule: corpus (%s, shipped)\n\n%s", project,
						    to_sandbox_paths(content, corpus_root)));
		}
	}

	if (!parts->len)
		return sp_strdup("");

	return sp_cat("\n\n", sp_join("\n\n", parts), NULL);
}

/**
 * @brief Gives the selector that decides which context each runtime is shown.
 *
 * @return The session's selector, shared.
 */

struct deterministic_context_selector *turn_context_context_selector(void)
{
	static struct deterministic_context_selector *selector;

	if (!selector)
		selector = deterministic_context_selector_new();

	return selector;
}

/**
 * @brief Creates one of the project's maps, as a candidate source.
 *
 * @param label  Whose map it is.
 * @param text   The map, its paths rewritten for the sandbox.
 * @param scope  Where it applies.
 * @return The part.
 */

static struct context_sources_corpus_part *corpus_part(const char *label, const char *text,
						       struct sp_strv *scope)
{
	struct context_sources_corpus_part *part = SP_NEW(struct context_sources_corpus_part);

	part->label = label;
	part->text = text;
	part->scope = scope;

	return part;
}

/**
 * @brief Gives the project's own maps, as turn_context_load_corpus_rules() finds them.
 *
 * Each carries whose it is: the workspace's own file in the tree, its
 * corpus root's, or the shipped map named after the project.
 *
 * @param workspace  The workspace of the turn.
 * @return The maps (struct context_sources_corpus_part *); NULL with a
 *         pending error.
 * @exception OSError when a map cannot be read.
 */

static struct sp_vec *corpus_rule_parts(const struct workspace_context *workspace)
{
	const char *project = sp_or(session_workspace_project(), "");
	const char *corpus_root = session_workspace_corpus_root();
	const char *roots[2] = { session_workspace_project_root(), corpus_root };
	struct sp_set *seen = sp_set_new();
	struct sp_vec *parts = sp_vec_new();
	struct sp_strv *names;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(roots); i++) {
		const char *root = sp_or(roots[i], "");
		char *path = sp_path_realpath(sp_path_join(root, TURN_CONTEXT_CORPUS_RULES_FILE,
							   NULL));
		struct sp_strv *scope;
		char *content;
		bool own;

		if (sp_set_has(seen, path) || !sp_fs_is_file(path))
			continue;

		sp_set_add(seen, path);
		content = sp_fs_read_text(path);

		if (!content)
			return NULL;

		content = sp_strip(content);

		if (!content[0])
			continue;

		own = sp_streq(sp_path_realpath(root), workspace->root) || !workspace->registered;
		scope = own ? sp_strv_of(CONTEXT_SELECTION_WORKSPACE, NULL) :
			      sp_strv_of(CONTEXT_SELECTION_PROJECTS, workspace->workspace_id, NULL);
		sp_vec_push(parts, corpus_part(sp_path_basename(root),
					       to_sandbox_paths(content, root), scope));
	}

	if (parts->len)
		return parts;

	names = sp_strv_of(project, NULL);

	if (sp_startswith(project, "workspace:"))
		sp_strv_push(names, strchr(project, ':') + 1);

	for (i = 0; i < names->len; i++) {
		char *path = sp_path_join(turn_context_shipped_corpus_rules(),
					  sp_fmt("%s.md", names->items[i]), NULL);
		char *content;

		if (!sp_fs_is_file(path))
			continue;

		content = sp_fs_read_text(path);

		if (!content)
			return NULL;

		content = sp_strip(content);

		if (content[0]) {
			sp_vec_push(parts, corpus_part(sp_fmt("%s, shipped", project),
						       to_sandbox_paths(content, corpus_root),
						       sp_strv_of(CONTEXT_SELECTION_PROJECTS,
								  names->items[i], NULL)));

			return parts;
		}
	}

	return parts;
}

/* Read once: the registry, or NULL when the deployment registers no provider. */

static bool registry_loaded;
static struct registry *capability_registry_instance;

/* Providers whose failure the operator has been told about this session. */

static struct sp_set *providers_reported;

/**
 * @brief Starts a capability provider from its registration.
 *
 * @param ctx     Unused.
 * @param config  The registration.
 * @param cwd     Directory the provider starts in.
 * @return The provider.
 */

static struct capability_provider *provider_for(void *ctx, const struct provider_config *config,
						const char *cwd)
{
	return mcp_provider_provider_for(config, cwd);
}

/**
 * @brief Closes the session's capability providers when the program ends.
 */

static void close_registry(void)
{
	if (capability_registry_instance)
		registry_close(capability_registry_instance);
}

/**
 * @brief Records one event of the turn's context selection.
 *
 * @param trace       Where to record it.
 * @param type        The event.
 * @param task_id     Task it belongs to.
 * @param session_id  Session it belongs to; NULL for none.
 * @param metadata    Its metadata, a dict.
 */

static void emit(struct trace_emitter *trace, enum event_type type, const char *task_id,
		 const char *session_id, sp_val *metadata)
{
	struct trace_fields fields = {
		.session_id = session_id,
		.status = EVENT_STATUS_OK,
		.metadata = metadata,
	};

	trace_emitter_emit(trace, type, sp_or(task_id, ""), &fields);
}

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
						   const char *task_id, const char *session_id)
{
	struct sp_strv *problems = NULL;
	struct sp_vec *configs;
	size_t i;

	if (registry_loaded)
		return capability_registry_instance;

	configs = capabilities_load_configs(turn_context_capabilities_file(), &problems);

	if (!configs)
		return NULL;

	capability_registry_instance = configs->len ?
		registry_new(configs, provider_for, NULL, session_workspace_project_root()) : NULL;
	registry_loaded = true;

	if (capability_registry_instance)
		atexit(close_registry);

	if (trace) {
		for (i = 0; i < configs->len; i++) {
			struct provider_config *config = static_cast<struct provider_config*>(configs->items[i]);
			struct sp_strv *tasks = config->tasks ? sp_set_sorted(config->tasks) :
								sp_strv_new();

			emit(trace, EVENT_TYPE_CAPABILITY_PROVIDER_REGISTERED, task_id, session_id,
			     spv_dict_of("provider", spv_str(config->id),
					 "protocol", spv_str(config->protocol),
					 "transport", spv_str(config->transport),
					 "scope", spv_from_strv(config->scope),
					 "tasks", spv_from_strv(tasks),
					 "write", spv_str(config->write),
					 "read", spv_from_strv(sp_set_sorted(config->read)), NULL));
		}

		for (i = 0; problems && i < problems->len; i++)
			emit(trace, EVENT_TYPE_EXTERNAL_CAPABILITY_FAILED, task_id, session_id,
			     spv_dict_of("stage", spv_str("registration"),
					 "reason", spv_str(problems->items[i]), NULL));
	}

	return capability_registry_instance;
}

/**
 * @brief Asks the operator to confirm what a capability is about to do.
 *
 * @param ctx     Unused.
 * @param prompt  The question.
 * @return Whether the operator agreed.
 */

static bool confirm(void *ctx, const char *prompt)
{
	return session_workspace_confirm(prompt);
}

/**
 * @brief Creates a candidate with the fields every candidate states.
 *
 * @param item_id      Its id.
 * @param type         Its source type.
 * @param source_id    Where it comes from.
 * @param text         What it says.
 * @return The candidate, with the defaults for every other field.
 */

static struct candidate *candidate(const char *item_id, enum source_type type,
				   const char *source_id, const char *text)
{
	struct candidate *item = candidate_new();

	item->item_id = item_id;
	item->source_type = type;
	item->source_id = source_id;
	item->text = sp_or(text, "");

	return item;
}

/**
 * @brief Creates one runtime item, as context_sources_runtime_candidates() takes it.
 *
 * @param item_id    Its id.
 * @param type       Its source type.
 * @param source     Where it comes from.
 * @param text       What it says; NULL or "" yields no candidate.
 * @param mandatory  Whether it must be shown.
 * @param bucket     Where a renderer puts it.
 * @return The item.
 */

static struct context_sources_runtime_item *runtime_item(const char *item_id,
							 enum source_type type,
							 const char *source, const char *text,
							 bool mandatory, const char *bucket)
{
	struct context_sources_runtime_item *item = SP_NEW(struct context_sources_runtime_item);

	item->item_id = item_id;
	item->source_type = type;
	item->source = source;
	item->text = text;
	item->mandatory = mandatory;
	item->bucket = bucket;

	return item;
}

/**
 * @brief Appends candidates a source produced, or reports its failure.
 *
 * @param shared  The candidates gathered so far.
 * @param found   What the source produced; NULL when it failed or found none.
 * @return 0, or -1 when the source failed with a pending error.
 */

static int extend(struct sp_vec *shared, struct sp_vec *found)
{
	if (!found)
		return sp_err() ? -1 : 0;

	sp_vec_extend(shared, found);

	return 0;
}

/**
 * @brief Rounds a duration to the thousandth.
 *
 * @param value  The duration.
 * @return The value rounded to three decimals.
 */

static double round3(double value)
{
	return round(value * 1000.0) / 1000.0;
}

/**
 * @brief Lists the ids of a list of knowledge records.
 *
 * @param records  struct record *.
 * @return A list value of their ids.
 */

static sp_val *record_ids(const struct sp_vec *records)
{
	sp_val *ids = spv_list();
	size_t i;

	for (i = 0; records && i < records->len; i++)
		spv_append(ids, spv_str(((struct record *)records->items[i])->record_id));

	return ids;
}

/**
 * @brief Gathers the candidates every phase of the turn chooses from.
 *
 * @param opts       The turn.
 * @param workspace  The workspace it runs in.
 * @param bound      Whether a standard is bound.
 * @param store      Receives the workspace knowledge store.
 * @param known      Receives the workspace knowledge selected for the request.
 * @param registry   Receives the capability registry, NULL when none.
 * @return The shared candidates (struct candidate *); NULL with a pending error.
 */

static struct sp_vec *
shared_candidates(const struct turn_context_select_turn_context_opts *opts,
		  struct workspace_context *workspace, bool bound, struct knowledge_store **store,
		  struct selection **known, struct registry **registry)
{
	static const enum lifecycle active[] = { LIFECYCLE_ACTIVE };
	struct sp_vec *shared = sp_vec_new();
	struct sp_vec *runtime = sp_vec_new();
	struct sp_vec *skills = sp_vec_new();
	struct sp_vec *parts, *records;
	struct candidate *item;
	size_t i;

	for (i = 0; opts->skills && i < opts->skills->len; i++) {
		struct knowledge_commands_library_skill *skill = static_cast<struct knowledge_commands_library_skill*>(opts->skills->items[i]);
		struct context_sources_skill_entry *entry =
			SP_NEW(struct context_sources_skill_entry);

		entry->name = skill->name;
		entry->text = skill->document;
		entry->names = skill->scope;
		sp_vec_push(skills, entry);
	}

	if (extend(shared, context_sources_rule_candidates(chat_settings_rules_dir())) < 0)
		return NULL;

	if (extend(shared, context_sources_learned_candidate(chat_settings_learned_rules_file())) <
	    0)
		return NULL;

	parts = corpus_rule_parts(workspace);

	if (!parts)
		return NULL;

	if (extend(shared, context_sources_corpus_rule_candidates(parts)) < 0)
		return NULL;

	if (extend(shared, context_sources_metadata_candidates(workspace)) < 0)
		return NULL;

	if (extend(shared, context_sources_skill_candidates(skills)) < 0)
		return NULL;

	sp_vec_push(runtime, runtime_item("memory:project", SOURCE_TYPE_PROJECT_MEMORY,
					  session_workspace_memories_file(), opts->memories, false,
					  "memories"));
	sp_vec_push(runtime, runtime_item("retrieval:corpus", SOURCE_TYPE_RETRIEVED_CORPUS,
					  "project_corpus", opts->retrieval, false, "retrieval"));

	if (extend(shared, context_sources_runtime_candidates(runtime)) < 0)
		return NULL;

	item = candidate("request", SOURCE_TYPE_USER_REQUEST, "user", opts->user_input);
	item->mandatory = true;
	item->rendered_by_runtime = true;
	sp_vec_push(shared, item);

	/*
	 * The workspace's own knowledge, checked against its sources first: one
	 * candidate, this workspace's by construction, since the store is only
	 * asked for this exact identity.
	 */

	*store = knowledge_commands_knowledge_store(opts->trace, opts->task_id, opts->session_id);

	if (!*store)
		return NULL;

	if (!knowledge_store_validate(*store, workspace->workspace_id, workspace->root) &&
	    sp_err())
		return NULL;

	records = knowledge_store_list(*store, workspace->workspace_id, active, 1);

	if (!records && sp_err())
		return NULL;

	*known = workspace_knowledge_select(records, opts->user_input);

	if (!*known)
		return NULL;

	if (!sp_empty((*known)->text) &&
	    !answer_scope_standalone_self_improvement(opts->user_input)) {
		item = candidate("knowledge:workspace", SOURCE_TYPE_WORKSPACE_KNOWLEDGE,
				 "workspace knowledge", (*known)->text);
		item->bucket = "knowledge";
		sp_vec_push(shared, item);

		for (i = 0; (*known)->conflicts && i < (*known)->conflicts->len; i++) {
			struct sp_vec *group = static_cast<struct sp_vec*>((*known)->conflicts->items[i]);
			sp_val *provenance = spv_list();
			size_t j;

			for (j = 0; j < group->len; j++)
				spv_append(provenance, spv_str(provenance_str(
					((struct record *)group->items[j])->provenance)));

			(*store)->audit((*store)->audit_ctx, "knowledge_conflict",
					spv_dict_of("workspace", spv_str(workspace->workspace_id),
						    "subject", spv_str(((struct record *)
								group->items[0])->subject),
						    "records", record_ids(group),
						    "provenance", provenance,
						    "reason", spv_str("active records disagree; "
								      "neither is preferred"),
						    NULL));
		}
	}

	/*
	 * Each registered provider is a candidate like a rule: its scope and
	 * task classes decide where it applies.
	 */

	*registry = turn_context_capability_registry(opts->trace, opts->task_id, opts->session_id);
	SP_PROPAGATE(NULL);

	if (*registry) {
		const char *id;
		struct provider_config *config;

		SP_MAP_FOREACH((*registry)->configs, id, config) {
			(void)id;
			item = candidate(sp_fmt("capability:%s", config->id),
					 SOURCE_TYPE_EXTERNAL_CAPABILITY,
					 sp_fmt("capabilities.json:%s", config->id), "");
			item->scope = config->scope;
			item->tasks = config->tasks;
			item->bucket = "capabilities";
			sp_vec_push(shared, item);
		}
	}

	if (!sp_empty(opts->history_text)) {
		item = candidate("session:history", SOURCE_TYPE_SESSION_CONTEXT, "conversation",
				 opts->history_text);
		item->mandatory = true;
		item->rendered_by_runtime = true;
		sp_vec_push(shared, item);
	}

	if (bound) {
		char *identity = sp_fmt("%s %s", spv_to_str(spv_get(opts->binding, "standard_id")),
					spv_to_str(spv_get(opts->binding, "revision")));
		struct standard_choice *choice = context_selection_select_standard(
			workspace, opts->user_input,
			context_selection_primary_phase(opts->turn_scope, true));
		sp_val *standard_id = spv_get(opts->binding, "standard_id");

		if (!choice)
			return NULL;

		item = candidate("standard:binding", SOURCE_TYPE_STANDARD_BINDING, identity, "");

		if (choice->standard && spv_is_str(standard_id) &&
		    sp_streq(choice->standard->id, spv_as_str(standard_id)))
			item->scope = sp_strv_of(CONTEXT_SELECTION_WORKSPACE, NULL);
		else
			item->scope = sp_strv_of(CONTEXT_SELECTION_NOWHERE,
						 sp_fmt("wrong standard: %s; the binding stays "
							"the operator's", choice->reason),
						 NULL);

		item->mandatory = true;
		item->rendered_by_runtime = true;
		sp_vec_push(shared, item);
		item = candidate("standard:retrieval", SOURCE_TYPE_RETRIEVED_STANDARD, identity, "");
		item->rendered_by_runtime = true;
		sp_vec_push(shared, item);
	}

	return shared;
}

/**
 * @brief Removes one item from a vector, compared by identity.
 *
 * @param v     The vector.
 * @param item  The item to remove.
 */

static void vec_remove(struct sp_vec *v, const void *item)
{
	ssize_t index = sp_vec_index(v, item);

	if (index >= 0)
		sp_vec_pop(v, index);
}

/**
 * @brief Renders what one phase is shown, and prepares its gateway.
 *
 * @param opts       The turn.
 * @param workspace  The workspace it runs in.
 * @param phase      The phase.
 * @param on_core    Whether the phase runs on the coding core.
 * @param selection  What was selected for it.
 * @param store      The workspace knowledge store.
 * @param known      The workspace knowledge selected for the request.
 * @param registry   The capability registry, NULL when none.
 * @return The dict the phase renders to; NULL with a pending error.
 */

static sp_val *render_phase(const struct turn_context_select_turn_context_opts *opts,
			    const struct workspace_context *workspace, const char *phase,
			    bool on_core, struct context_selection *selection,
			    struct knowledge_store *store, const struct selection *known,
			    struct registry *registry)
{
	struct sp_strv *texts = sp_strv_new();
	struct sp_strv *admitted = sp_strv_new();
	struct sp_buf *coding = sp_buf_new();
	const char *skills_text = "";
	const char *knowledge;
	sp_val *out;
	size_t i;

	for (i = 0; i < selection->selected->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(selection->selected->items[i]);

		if (sp_streq(item->bucket, "skills"))
			sp_strv_push(texts, item->text);
	}

	if (texts->len)
		skills_text = sp_cat("\n\n## Skills available in this workspace\n\nProcedures "
				     "learned from past tasks. Follow one only when it fits the "
				     "task at hand.\n\n",
				     sp_join("\n\n---\n\n", texts), NULL);

	knowledge = context_selection_text(selection, "knowledge");
	out = spv_dict_of(
		"global_rules", spv_str(context_selection_text(selection, "global_rules")),
		"project_rules", spv_str(sp_cat(context_selection_text(selection, "project_rules"),
						context_selection_text(selection, "metadata"), NULL)),
		"memories", spv_str(context_selection_text(selection, "memories")),
		"skills", spv_str(skills_text),
		"retrieval", spv_str(context_selection_text(selection, "retrieval")),
		"knowledge", spv_str(knowledge),
		"knowledge_door", NULL,
		"coding_context", spv_str(""),
		NULL);

	sp_buf_add(coding, spv_get_str(out, "global_rules"));
	sp_buf_add(coding, spv_get_str(out, "project_rules"));
	sp_buf_add(coding, spv_get_str(out, "memories"));
	sp_buf_add(coding, spv_get_str(out, "skills"));
	sp_buf_add(coding, knowledge);

	if (on_core)
		sp_buf_add(coding, RUNTIME_STATUS_HINT);

	/*
	 * A new workspace must be able to learn its first fact; proposals stay
	 * inert until the operator reviews them.
	 */

	if (on_core && (!sp_empty(knowledge) || opts->write))
		spv_set(out, "knowledge_door",
			spv_ptr(workspace_knowledge_door_new(store, workspace->workspace_id),
				"workspace_knowledge_door"));

	if (on_core && opts->write)
		sp_buf_add(coding,
			   "\n\n## Learning from this task\n"
			   "When a durable project fact or reusable build procedure is established "
			   "by concrete evidence, consider proposing it via "
			   "spear-knowledge propose '<JSON with kind, subject, statement, tags>'. "
			   "Include the conditions and relevant source path in the statement. "
			   "Do not record transient failures, guesses or secrets. Proposals are "
			   "not active knowledge until reviewed; no extra work is required "
			   "merely to produce a proposal.\n");

	if (!sp_empty(knowledge) && on_core)
		store->audit(store->audit_ctx, "knowledge_selected",
			     spv_dict_of("workspace", spv_str(workspace->workspace_id),
					 "phase", spv_str(phase),
					 "mode", spv_str(known->mode),
					 "shown", record_ids(known->shown),
					 "indexed", spv_int(known->indexed ?
							    (int64_t)known->indexed->len : 0),
					 "tokens", spv_int(context_selection_estimate_tokens(
						 knowledge)),
					 "reason", spv_str("the workspace's active knowledge"),
					 NULL));

	for (i = 0; i < selection->selected->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(selection->selected->items[i]);
		const char *colon;

		if (!sp_streq(item->bucket, "capabilities"))
			continue;

		colon = strchr(item->item_id, ':');
		sp_strv_push(admitted, colon ? colon + 1 : item->item_id);
	}

	spv_set(out, "gateway", NULL);
	spv_set(out, "capabilities", spv_str(""));

	if (admitted->len && on_core) {
		struct gateway *gateway = gateway_new(registry, admitted);
		const char *provider_id;
		const char *reason;
		char *capabilities;

		gateway->workspace = workspace->workspace_id;
		gateway->phase = phase;
		gateway->trace = opts->trace;
		gateway->task_id = sp_or(opts->task_id, "");
		gateway->session_id = opts->session_id;
		gateway->confirm = confirm;
		gateway->confirm_ctx = NULL;
		gateway->read_only = sp_streq(phase, CONTEXT_SELECTION_GENERAL);
		spv_set(out, "gateway", spv_ptr(gateway, "gateway"));
		capabilities = gateway_prepare(gateway);

		if (!capabilities)
			return NULL;

		spv_set(out, "capabilities", spv_str(capabilities));
		sp_buf_add(coding, capabilities);

		if (!providers_reported)
			providers_reported = sp_set_new();

		SP_MAP_FOREACH(gateway->failed, provider_id, reason) {
			if (sp_set_has(providers_reported, provider_id))
				continue;

			sp_set_add(providers_reported, provider_id);
			sp_print("%s  ⎿  capability provider unavailable — %s; "
				 "continuing without it%s",
				 C_DIM, reason, C_RST);
		}
	} else if (admitted->len) {
		/*
		 * A change in a standard-bound session that is not about the
		 * standard runs on the legacy runtime, which has no gateway:
		 * the scope's admission is recorded rather than dropped.
		 */

		spv_set(out, "capabilities_unsupported", spv_from_strv(admitted));

		if (opts->trace)
			emit(opts->trace, EVENT_TYPE_CAPABILITY_FAMILY_SELECTED, opts->task_id,
			     opts->session_id,
			     spv_dict_of("workspace", spv_str(workspace->workspace_id),
					 "phase", spv_str(phase),
					 "family", spv_str("EXTERNAL"),
					 "mode", spv_str("UNSUPPORTED"),
					 "providers", spv_from_strv(admitted),
					 "reason", spv_str("the legacy runtime has no capability "
							   "gateway"),
					 NULL));
	}

	spv_set(out, "coding_context", spv_str(sp_buf_str(coding)));

	return out;
}

/**
 * @brief Gives the output reservation of a phase.
 *
 * @param on_core  Whether the phase runs on the coding core.
 * @param reserve  Receives the reservation, in tokens.
 * @return 0, or -1 with ValueError pending when SPEAR_MAX_TOKENS is not an
 *         integer.
 */

static int output_reserve(bool on_core, int64_t *reserve)
{
	int64_t ctx_limit = model_io_ctx_limit();

	if (on_core) {
		*reserve = (!ctx_limit || ctx_limit > 2 * LOOP_MAX_TOKENS) ? LOOP_MAX_TOKENS :
								       ctx_limit / 4;

		return 0;
	}

	*reserve = sp_to_int(sp_env_get("SPEAR_MAX_TOKENS", "8192"));

	return sp_err() ? -1 : 0;
}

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
turn_context_select_turn_context(const struct turn_context_select_turn_context_opts *opts)
{
	struct turn_context_select_turn_context_result *result;
	struct prompt_build_opts prompt_opts = { .project_rules = "" };
	struct workspace_context_binding binding_ns;
	const char *project = session_workspace_project();
	struct workspace_context *workspace;
	struct knowledge_store *store = NULL;
	struct selection *known = NULL;
	struct registry *registry = NULL;
	struct sp_vec *shared, *legacy, *coding, *runtime;
	struct sp_map *selections = sp_map_new();
	sp_val *rendered = spv_dict();
	struct sp_strv *phases;
	struct candidate *item;
	double started = sp_time_perf_counter();
	bool bound = spv_truthy(opts->binding);
	sp_val *projects;
	char *core_base;
	size_t p, i;

	projects = corpus_registry_load_projects();

	if (!projects && sp_err())
		return NULL;

	binding_ns.standard_id = spv_get(opts->binding, "standard_id");
	binding_ns.revision = spv_get(opts->binding, "revision");
	workspace = workspace_context_from_session(project, opts->project_spec,
						   spv_has(projects, sp_or(project, "")),
						   session_workspace_project_root(),
						   session_workspace_corpus_root(),
						   opts->project_commands,
						   bound ? &binding_ns : NULL);

	if (!workspace)
		return NULL;

	shared = shared_candidates(opts, workspace, bound, &store, &known, &registry);

	if (!shared)
		return NULL;

	core_base = prompt_build(session_workspace_project_root(), sp_strv_new(), "",
				 &prompt_opts);

	if (!core_base)
		return NULL;

	runtime = sp_vec_new();
	sp_vec_push(runtime, runtime_item("system:instructions", SOURCE_TYPE_SYSTEM_RUNTIME,
					  opts->system_source, opts->system_instructions, true,
					  "system"));
	sp_vec_push(runtime, runtime_item("system:tool-guide", SOURCE_TYPE_SYSTEM_RUNTIME,
					  "tool_guide", opts->tool_guide, true, "system"));
	sp_vec_push(runtime, runtime_item("project:working-directory", SOURCE_TYPE_SYSTEM_RUNTIME,
					  "workspace_runtime", opts->working_directory, true,
					  "system"));
	legacy = context_sources_runtime_candidates(runtime);

	if (!legacy) {
		SP_PROPAGATE(NULL);
		legacy = sp_vec_new();
	}

	item = candidate("system:coding-core", SOURCE_TYPE_SYSTEM_RUNTIME, "agent/prompt.c",
			 core_base);
	item->mandatory = true;
	item->rendered_by_runtime = true;
	coding = sp_vec_new();
	sp_vec_push(coding, item);

	phases = context_selection_phases(opts->turn_scope, bound, opts->write);

	if (!phases)
		return NULL;

	for (p = 0; p < phases->len; p++) {
		const char *phase = phases->items[p];
		bool on_core = context_selection_runs_on_coding_core(phase, bound);
		struct sp_vec *candidates = sp_vec_copy(shared);
		struct sp_vec *procedures = sp_vec_new();
		struct context_selection *selection;
		struct budget *budget = budget_new();
		int64_t mandatory = 0, reserve, selected_tokens = 0;
		int64_t ctx_limit = model_io_ctx_limit();
		sp_val *dropped;
		double clock;
		sp_val *out;

		sp_vec_extend(candidates, on_core ? coding : legacy);

		for (i = 0; i < candidates->len; i++) {
			struct candidate *candidate_item = static_cast<struct candidate*>(candidates->items[i]);

			if (candidate_item->mandatory)
				mandatory += context_selection_estimate_tokens(candidate_item->text);
		}

		if (output_reserve(on_core, &reserve) < 0)
			return NULL;

		budget->window = ctx_limit ? ctx_limit : MODEL_IO_DEFAULT_CTX;
		budget->output_reservation = reserve;
		budget->mandatory_tokens = mandatory;

		if (opts->trace)
			emit(opts->trace, EVENT_TYPE_CONTEXT_SELECTION_STARTED, opts->task_id,
			     opts->session_id,
			     spv_dict_of("phase", spv_str(phase),
					 "workspace", workspace_context_to_dict(workspace),
					 "candidates", spv_int((int64_t)candidates->len), NULL));

		clock = sp_time_perf_counter();
		selection = deterministic_context_selector_select(turn_context_context_selector(),
								  workspace, phase, candidates,
								  opts->user_input, budget);

		if (!selection)
			return NULL;

		selection->elapsed_ms = (sp_time_perf_counter() - clock) * 1000;

		for (i = 0; i < selection->selected->len; i++) {
			struct candidate *selected = static_cast<struct candidate*>(selection->selected->items[i]);

			if (sp_streq(selected->bucket, "skills"))
				sp_vec_push(procedures, selected);
		}

		for (i = TURN_CONTEXT_MAX_SKILLS; i < procedures->len; i++) {
			struct candidate *extra = static_cast<struct candidate*>(procedures->items[i]);
			struct context_selection_decision *decision =
				context_selection_decision_new();

			vec_remove(selection->selected, extra);
			decision->item_id = extra->item_id;
			decision->source_type = source_type_str(extra->source_type);
			decision->source_id = extra->source_id;
			decision->workspace = workspace->workspace_id;
			decision->reason = sp_fmt("skill limit: %d per turn",
						  TURN_CONTEXT_MAX_SKILLS);
			decision->priority = candidate_rank(extra);
			decision->chars = (int64_t)sp_cplen(extra->text);
			decision->tokens = context_selection_estimate_tokens(extra->text);
			decision->selected = false;
			sp_vec_push(selection->decisions, decision);
		}

		out = render_phase(opts, workspace, phase, on_core, selection, store, known,
				   registry);

		if (!out)
			return NULL;

		sp_map_set(selections, phase, selection);
		spv_set(rendered, phase, out);

		if (!opts->trace)
			continue;

		for (i = 0; i < selection->decisions->len; i++) {
			struct context_selection_decision *decision =
				static_cast<struct context_selection_decision*>(selection->decisions->items[i]);
			sp_val *metadata = spv_dict_of("phase", spv_str(phase), NULL);

			spv_update(metadata, context_selection_decision_to_dict(decision));
			emit(opts->trace, decision->selected ? EVENT_TYPE_CONTEXT_SELECTED :
							       EVENT_TYPE_CONTEXT_REJECTED,
			     opts->task_id, opts->session_id, metadata);

			if (decision->selected)
				selected_tokens += decision->tokens;
		}

		dropped = selection->dropped_for_budget ?
				  spv_from_strv(selection->dropped_for_budget) : spv_list();
		emit(opts->trace, EVENT_TYPE_CONTEXT_BUDGET_APPLIED, opts->task_id,
		     opts->session_id,
		     spv_dict_of("phase", spv_str(phase),
				 "window", spv_int(budget->window),
				 "output_reservation", spv_int(budget->output_reservation),
				 "mandatory_tokens", spv_int(budget->mandatory_tokens),
				 "available", spv_int(budget_available(budget)),
				 "dropped", dropped,
				 "selector_ms", spv_float(round3(selection->elapsed_ms)),
				 "selected_tokens", spv_int(selected_tokens), NULL));
	}

	if (opts->trace)
		emit(opts->trace, EVENT_TYPE_CONTEXT_BUDGET_APPLIED, opts->task_id,
		     opts->session_id,
		     spv_dict_of("phase", spv_str("all"),
				 "phases", spv_from_strv(sp_map_keys(selections)),
				 "total_ms", spv_float(round3((sp_time_perf_counter() - started) *
							      1000)),
				 NULL));

	result = SP_NEW(struct turn_context_select_turn_context_result);
	result->workspace = workspace;
	result->selections = selections;
	result->rendered = rendered;

	return result;
}
