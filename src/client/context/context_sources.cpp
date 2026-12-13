/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The context a turn could be shown, read from rule files, project maps,
 * skills, the workspace record and the runtime into selectable candidates.
 * Nothing here decides; the selector does.
 */

#include <client/context/context_sources.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>

#define HEADER "\\A---\\s*\\n(.*?)\\n---\\s*(?:\\n|\\Z)"

/**
 * @brief Gives the task classes a rule header may name.
 *
 * @return The set implementation, mixed, normative, general.
 */

static const struct sp_set *known_tasks(void)
{
	static struct sp_set *tasks;

	if (!tasks)
		tasks = sp_set_of("implementation", "mixed", "normative", "general", NULL);

	return tasks;
}

/**
 * @brief Splits a header value on commas and white space.
 *
 * @param text  Header value; NULL reads as "".
 * @return The non-empty items, in order.
 */

static struct sp_strv *values(const char *text)
{
	struct sp_strv *parts = sp_re_split_p("[,\\s]+", 0, sp_strip(text ? text : ""), 0);
	struct sp_strv *found = sp_strv_new();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (!sp_empty(parts->items[i]))
			sp_strv_push(found, parts->items[i]);
	}

	return found;
}

/**
 * @brief Builds a scope of one kind followed by its values.
 *
 * @param kind  Scope kind.
 * @param rest  Its values; may be NULL.
 * @return The scope.
 */

static struct sp_strv *scope_of(const char *kind, const struct sp_strv *rest)
{
	struct sp_strv *scope = sp_strv_of(kind, NULL);

	if (rest)
		sp_strv_extend(scope, rest);

	return scope;
}

/**
 * @brief Reads the header and the body of a rule file.
 *
 * @param content  Whole text of the rule file.
 * @return The scope, task classes, paths, priority, id and body.
 */

struct context_sources_parse_rule_result *context_sources_parse_rule(const char *content)
{
	struct context_sources_parse_rule_result *out =
		SP_NEW(struct context_sources_parse_rule_result);
	struct sp_match *match = sp_re_match_p(HEADER, SP_RE_S, content);
	struct sp_map *fields = sp_map_new();
	struct sp_strv *vals;
	struct sp_vec *lines;
	const char *scope_text, *tasks_text, *priority_text;
	char *kind, *value;
	int64_t priority;
	size_t i;

	out->paths = sp_strv_new();
	out->rule_id = "";

	if (!match) {
		out->scope = sp_strv_of(CONTEXT_SELECTION_NOWHERE, CONTEXT_SOURCES_NO_SCOPE, NULL);
		out->body = sp_strip(content);

		return out;
	}

	lines = sp_re_finditer_p("^(\\w+):\\s*(.*?)\\s*$", SP_RE_M, sp_match_group(match, 1));

	for (i = 0; i < lines->len; i++) {
		struct sp_match *line = static_cast<struct sp_match*>(lines->items[i]);

		sp_map_set(fields, sp_match_group(line, 1), (void *)sp_match_group(line, 2));
	}

	out->body = sp_strip(content + sp_match_end(match, 0));
	scope_text = static_cast<const char*>(sp_map_get(fields, "scope"));
	sp_partition(scope_text ? scope_text : "", " ", &kind, &value);
	vals = values(value);

	if (sp_streq(kind, "global") && !vals->len) {
		out->scope = scope_of(CONTEXT_SELECTION_GENERIC, NULL);
	} else if (sp_streq(kind, "corpus") && vals->len) {
		out->scope = scope_of(CONTEXT_SELECTION_PROJECTS, vals);
	} else if (sp_streq(kind, "family") && vals->len) {
		out->scope = scope_of(CONTEXT_SELECTION_PROJECTS, NULL);

		for (i = 0; i < vals->len; i++)
			sp_strv_push(out->scope, sp_cat(WORKSPACE_CONTEXT_FAMILY_PREFIX,
							sp_casefold(vals->items[i]), NULL));
	} else if (sp_streq(kind, "path") && vals->len) {
		out->scope = scope_of(CONTEXT_SELECTION_HOST_PATHS, vals);
	} else {
		out->scope = sp_strv_of(CONTEXT_SELECTION_NOWHERE,
					"its scope header cannot be read", NULL);
	}

	tasks_text = static_cast<const char*>(sp_map_get(fields, "tasks"));

	if (!sp_empty(tasks_text)) {
		struct sp_strv *names = values(tasks_text);
		struct sp_set *unknown;

		out->tasks = sp_set_new();

		for (i = 0; i < names->len; i++)
			sp_set_add(out->tasks, sp_lower(names->items[i]));

		if (!sp_set_issubset(out->tasks, known_tasks())) {
			unknown = sp_set_difference(out->tasks, known_tasks());
			out->scope = sp_strv_of(CONTEXT_SELECTION_NOWHERE,
						sp_cat("unknown task classes: ",
						       sp_join(", ", sp_set_sorted(unknown)), NULL),
						NULL);
		}
	}

	priority_text = static_cast<const char*>(sp_map_get(fields, "priority"));

	if (!sp_empty(priority_text) && sp_parse_int(priority_text, &priority))
		out->priority = spv_int(priority);

	out->paths = values(static_cast<const char*>(sp_map_get(fields, "paths")));
	out->rule_id = sp_or(static_cast<const char*>(sp_map_get(fields, "id")), "");

	return out;
}

/**
 * @brief Reads every *.md of a rules directory, in file-name order.
 *
 * @param rules_dir  Directory of rule files; NULL, "" or a missing one gives nothing.
 * @return struct candidate *, one per rule with a body; NULL with a pending error.
 * @exception OSError when a rule file cannot be read.
 * @exception UnicodeDecodeError when a rule file is not UTF-8.
 */

struct sp_vec *context_sources_rule_candidates(const char *rules_dir)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_strv *names;
	size_t i;

	if (sp_empty(rules_dir) || !sp_fs_is_dir(rules_dir))
		return found;

	names = sp_fs_listdir(rules_dir);

	if (!names)
		return NULL;

	sp_strv_sort(names);

	for (i = 0; i < names->len; i++) {
		const char *name = names->items[i];
		char *path = sp_path_join(rules_dir, name, NULL);
		struct context_sources_parse_rule_result *rule;
		struct candidate *candidate;
		char *text, *stem, *ext, *title;

		if (!sp_endswith(name, ".md") || !sp_fs_is_file(path))
			continue;

		text = sp_fs_read_text(path);

		if (!text)
			return NULL;

		rule = context_sources_parse_rule(sp_strip(text));

		if (sp_empty(rule->body))
			continue;

		sp_path_splitext(name, &stem, &ext);
		title = sp_re_sub_p("^\\d+-", 0, "", stem, 0);
		candidate = candidate_new();
		candidate->item_id =
			sp_cat("rule:", sp_empty(rule->rule_id) ? title : rule->rule_id, NULL);
		candidate->source_type = SOURCE_TYPE_PROJECT_RULE;
		candidate->source_id = sp_cat("rules.d/", name, NULL);
		candidate->text = sp_cat("\n\n## Rule: ", title, "\n\n", rule->body, NULL);
		candidate->scope = rule->scope;
		candidate->tasks = rule->tasks;
		candidate->paths = rule->paths;
		candidate->priority = rule->priority;
		candidate->bucket = "global_rules";
		sp_vec_push(found, candidate);
	}

	return found;
}

/**
 * @brief Reads the rules the operator taught, which are true everywhere.
 *
 * @param path  File of learned rules; NULL, "" or a missing one gives nothing.
 * @return struct candidate *, at most one; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 * @exception UnicodeDecodeError when the file is not UTF-8.
 */

struct sp_vec *context_sources_learned_candidate(const char *path)
{
	struct sp_vec *found = sp_vec_new();
	struct candidate *candidate;
	char *text, *body;

	if (sp_empty(path) || !sp_fs_is_file(path))
		return found;

	text = sp_fs_read_text(path);

	if (!text)
		return NULL;

	body = sp_strip(text);

	if (!*body)
		return found;

	candidate = candidate_new();
	candidate->item_id = "rule:learned";
	candidate->source_type = SOURCE_TYPE_PROJECT_RULE;
	candidate->source_id = sp_path_basename(path);
	candidate->text = sp_cat("\n\n## Rule: learned\n\n", body, NULL);
	candidate->scope = sp_strv_of(CONTEXT_SELECTION_GENERIC, NULL);
	candidate->tasks = sp_set_difference(known_tasks(), sp_set_of("normative", NULL));
	candidate->bucket = "global_rules";
	sp_vec_push(found, candidate);

	return found;
}

/**
 * @brief Turns a project's own maps into candidates.
 *
 * @param parts  struct context_sources_corpus_part *; parts without text are skipped.
 * @return struct candidate *, one per part with text.
 */

struct sp_vec *context_sources_corpus_rule_candidates(const struct sp_vec *parts)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; parts && i < parts->len; i++) {
		const struct context_sources_corpus_part *part = static_cast<const struct context_sources_corpus_part*>(parts->items[i]);
		struct candidate *candidate;

		if (sp_empty(part->text))
			continue;

		candidate = candidate_new();
		candidate->item_id = sp_cat("rule:corpus:", part->label, NULL);
		candidate->source_type = SOURCE_TYPE_PROJECT_RULE;
		candidate->source_id = part->label;
		candidate->text = sp_cat("\n\n## Rule: corpus (", part->label, ")\n\n", part->text,
					 NULL);
		candidate->scope = part->scope ? part->scope : sp_strv_new();
		candidate->bucket = "project_rules";
		sp_vec_push(found, candidate);
	}

	return found;
}

/**
 * @brief Turns retrieved skills into candidates.
 *
 * A skill applies where its scope names the project; "any" must be written to
 * make it generic, and a skill that declares nothing applies nowhere.
 *
 * @param skills  struct context_sources_skill_entry *.
 * @return struct candidate *, one per skill.
 */

struct sp_vec *context_sources_skill_candidates(const struct sp_vec *skills)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; skills && i < skills->len; i++) {
		const struct context_sources_skill_entry *skill = static_cast<const struct context_sources_skill_entry*>(skills->items[i]);
		const struct sp_strv *names = skill->names;
		struct candidate *candidate = candidate_new();

		if (!names || !names->len)
			candidate->scope = sp_strv_of(CONTEXT_SELECTION_NOWHERE,
						      CONTEXT_SOURCES_NO_SCOPE, NULL);
		else if (sp_strv_contains(names, "any"))
			candidate->scope = sp_strv_of(CONTEXT_SELECTION_GENERIC, NULL);
		else
			candidate->scope = scope_of(CONTEXT_SELECTION_PROJECTS, names);

		candidate->item_id = sp_cat("skill:", skill->name, NULL);
		candidate->source_type = SOURCE_TYPE_PROJECT_SKILL;
		candidate->source_id = sp_cat("skills/", skill->name, NULL);
		candidate->text = skill->text ? skill->text : "";
		candidate->bucket = "skills";
		sp_vec_push(found, candidate);
	}

	return found;
}

/**
 * @brief Describes compactly what the workspace declares about itself.
 *
 * @param workspace  Workspace of the session.
 * @return struct candidate *: its identity when registered, its build and
 *         test commands when it has any.
 */

struct sp_vec *context_sources_metadata_candidates(const struct workspace_context *workspace)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_strv *commands = sp_strv_new();
	struct candidate *candidate;

	if (workspace->registered) {
		candidate = candidate_new();
		candidate->item_id = "project:identity";
		candidate->source_type = SOURCE_TYPE_PROJECT_METADATA;
		candidate->source_id = "projects.json";
		candidate->text = sp_cat("\n\n## Project\n\nWorkspace: ", workspace->workspace_id,
					 ".", NULL);
		candidate->bucket = "metadata";
		sp_vec_push(found, candidate);
	}

	if (!sp_empty(workspace->build_command))
		sp_strv_push(commands, sp_cat("build: `", workspace->build_command, "`", NULL));

	if (!sp_empty(workspace->test_command))
		sp_strv_push(commands, sp_cat("test: `", workspace->test_command, "`", NULL));

	if (commands->len) {
		candidate = candidate_new();
		candidate->item_id = "project:build";
		candidate->source_type = SOURCE_TYPE_BUILD_METADATA;
		candidate->source_id = workspace->build_source;
		candidate->text = sp_cat("\n\nThe project's own verification (",
					 workspace->build_source, "): ", sp_join("; ", commands),
					 ".", NULL);
		candidate->bucket = "metadata";
		sp_vec_push(found, candidate);
	}

	return found;
}

/**
 * @brief Turns the runtime's own items into candidates of the workspace.
 *
 * @param items  struct context_sources_runtime_item *; items without text are skipped.
 * @return struct candidate *, one per item with text.
 */

struct sp_vec *context_sources_runtime_candidates(const struct sp_vec *items)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; items && i < items->len; i++) {
		const struct context_sources_runtime_item *item = static_cast<const struct context_sources_runtime_item*>(items->items[i]);
		struct candidate *candidate;

		if (sp_empty(item->text))
			continue;

		candidate = candidate_new();
		candidate->item_id = item->item_id;
		candidate->source_type = item->source_type;
		candidate->source_id = item->source;
		candidate->text = item->text;
		candidate->scope = sp_strv_of(CONTEXT_SELECTION_WORKSPACE, NULL);
		candidate->mandatory = item->mandatory;
		candidate->bucket = item->bucket;
		sp_vec_push(found, candidate);
	}

	return found;
}
