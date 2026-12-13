/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The workspace a turn runs in: its identity, what it declares about its
 * build and its standards, and the names a project-scoped rule may use for it.
 */

#include <client/context/workspace_context.h>

#include <client/evidence/project_build.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#define FAMILY_NAME "[a-z0-9][a-z0-9_.-]*"

/**
 * @brief Tells whether a registry name would read as a family in a scope.
 *
 * @param name  Registry name of a project.
 * @return true when the name starts with the family prefix, case ignored.
 */

bool workspace_context_reserved_project_id(const char *name)
{
	return sp_startswith(sp_casefold(name), WORKSPACE_CONTEXT_FAMILY_PREFIX);
}

/**
 * @brief Reads the families a registry entry declares.
 *
 * Membership is what the entry says under "families" and nothing else.
 *
 * @param spec  Registry entry of the project; NULL reads as an empty one.
 * @param bad   Receives the values that are not family names; may be NULL.
 * @return The declared families, case-folded, first occurrences in order.
 */

struct sp_strv *workspace_context_project_families(const sp_val *spec, struct sp_strv **bad)
{
	sp_val *raw = spv_get(spec, "families");
	struct sp_strv *good = sp_strv_new();
	struct sp_strv *wrong = sp_strv_new();
	sp_val *values, *value;

	if (!spv_truthy(raw))
		values = spv_list();
	else if (spv_is_list(raw))
		values = raw;
	else
		values = spv_list_of(1, raw);

	SPV_LIST_FOREACH(values, value) {
		char *name = sp_casefold(sp_strip(spv_to_str(value)));

		if (spv_is_str(value) && sp_re_fullmatch_p(FAMILY_NAME, 0, name))
			sp_strv_push(good, name);
		else
			sp_strv_push(wrong, spv_to_str(value));
	}

	if (bad)
		*bad = wrong;

	return sp_strv_unique(good);
}

/**
 * @brief Allocates a workspace with the default field values.
 *
 * @return A workspace whose build source is "none" and whose families are
 *         CODING and GENERAL; every collection is empty.
 */

struct workspace_context *workspace_context_new(void)
{
	struct workspace_context *self = SP_NEW(struct workspace_context);

	self->workspace_id = "";
	self->root = "";
	self->corpus_root = "";
	self->kind = "";
	self->corpora = sp_strv_new();
	self->build_command = "";
	self->test_command = "";
	self->build_source = "none";
	self->standards = sp_vec_new();
	self->check_bindings = sp_strv_new();
	self->families = sp_strv_of(WORKSPACE_CONTEXT_CODING, WORKSPACE_CONTEXT_GENERAL, NULL);
	self->project_families = sp_strv_new();

	return self;
}

/**
 * @brief Lists what a project-scoped rule may name to apply to this workspace.
 *
 * The registered project, its own parts and the families it declares, the
 * latter as family:<name>. An unregistered tree answers to nothing.
 *
 * @param self  Workspace.
 * @return The set of names, empty for an unregistered tree.
 */

struct sp_set *workspace_context_names(const struct workspace_context *self)
{
	struct sp_set *names = sp_set_new();
	size_t i;

	if (!self->registered)
		return names;

	sp_set_add(names, self->workspace_id);

	for (i = 0; i < self->corpora->len; i++)
		sp_set_add(names, self->corpora->items[i]);

	for (i = 0; i < self->project_families->len; i++)
		sp_set_add(names, sp_cat(WORKSPACE_CONTEXT_FAMILY_PREFIX,
					 self->project_families->items[i], NULL));

	if (sp_startswith(self->workspace_id, "workspace:"))
		sp_set_add(names, sp_strv_at(sp_split_n(self->workspace_id, ":", 1), 1));

	return names;
}

/**
 * @brief Tells whether this is a registered project that declares a family.
 *
 * This is the project_bound property of the workspace; the name differs from
 * it because workspace_context_project_bound() is the module-level form.
 *
 * @param self  Workspace.
 * @return true when a request that names no subject is about this tree.
 */

bool workspace_context_is_project_bound(const struct workspace_context *self)
{
	return self->registered && self->project_families->len > 0;
}

/**
 * @brief Tells whether this workspace's trees lie under a host directory.
 *
 * @param self       Workspace.
 * @param directory  Host directory; a leading ~ is expanded.
 * @return true when the root or the corpus root is the directory or below it.
 */

bool workspace_context_under(const struct workspace_context *self, const char *directory)
{
	const char *roots[2] = { self->root, self->corpus_root };
	char *base, *below;
	size_t i;

	base = sp_path_realpath(sp_path_expanduser(directory));
	if (!base) {
		sp_err_clear();
		return false;
	}

	base = sp_rstrip_chars(base, "/");
	below = sp_cat(base, "/", NULL);

	for (i = 0; i < SP_ARRAY_LEN(roots); i++) {
		if (sp_empty(roots[i]))
			continue;

		if (sp_streq(roots[i], base) || sp_startswith(roots[i], below))
			return true;
	}

	return false;
}

/**
 * @brief Renders one declared standard as an [id, revision] list.
 *
 * @param standard  Standard.
 * @return The two-item list.
 */

static sp_val *standard_to_list(const struct workspace_context_standard *standard)
{
	return spv_list_of(2, spv_str(standard->id), spv_str(standard->revision));
}

/**
 * @brief Renders the workspace as a JSON-ready dict.
 *
 * @param self  Workspace.
 * @return A dict with one key per field; standards are [id, revision] lists.
 */

sp_val *workspace_context_to_dict(const struct workspace_context *self)
{
	sp_val *standards = spv_list();
	size_t i;

	for (i = 0; i < self->standards->len; i++)
		spv_append(standards,
			   standard_to_list(SP_VEC_AT(struct workspace_context_standard,
						      self->standards, i)));

	return spv_dict_of(
		"workspace_id", spv_str(self->workspace_id),
		"registered", spv_bool(self->registered),
		"root", spv_str(self->root),
		"corpus_root", spv_str(self->corpus_root),
		"kind", spv_str(self->kind),
		"corpora", spv_from_strv(self->corpora),
		"build_command", spv_str(self->build_command),
		"test_command", spv_str(self->test_command),
		"build_source", spv_str(self->build_source),
		"standards", standards,
		"bound_standard",
		self->bound_standard ? standard_to_list(self->bound_standard) : NULL,
		"check_bindings", spv_from_strv(self->check_bindings),
		"applicability_declarations", spv_int(self->applicability_declarations),
		"families", spv_from_strv(self->families),
		"project_families", spv_from_strv(self->project_families),
		NULL);
}

/**
 * @brief Renders a value as text, an empty or missing one as "".
 *
 * @param value  Any value.
 * @return The text of a truthy value, else "".
 */

static const char *text_or_empty(const sp_val *value)
{
	return spv_truthy(value) ? spv_to_str(value) : "";
}

/**
 * @brief Appends a standard unless the same identifier and revision are there.
 *
 * @param found     struct workspace_context_standard *, in declaration order.
 * @param seen      Identities already appended.
 * @param id        Identifier of the standard.
 * @param revision  Its revision, possibly "".
 */

static void add_standard(struct sp_vec *found, struct sp_set *seen, const char *id,
			 const char *revision)
{
	struct workspace_context_standard *standard;

	if (!sp_set_add(seen, sp_cat(id, "\x1f", revision, NULL)))
		return;

	standard = SP_NEW(struct workspace_context_standard);
	standard->id = id;
	standard->revision = revision;
	sp_vec_push(found, standard);
}

/**
 * @brief Lists the standards a project declares.
 *
 * Its "standards" key, and every standard its conformance checks and
 * applicability declarations name.
 *
 * @param spec  Registry entry of the project.
 * @return struct workspace_context_standard *, first occurrences in order.
 */

static struct sp_vec *declared_standards(const sp_val *spec)
{
	static const char *const keys[] = { "normative_checks", "normative_applicability" };
	struct sp_vec *found = sp_vec_new();
	struct sp_set *seen = sp_set_new();
	sp_val *entries, *entry;
	size_t i;

	entries = spv_get(spec, "standards");

	SPV_LIST_FOREACH(entries, entry) {
		if (spv_is_dict(entry) && spv_truthy(spv_get(entry, "id")))
			add_standard(found, seen, spv_to_str(spv_get(entry, "id")),
				     text_or_empty(spv_get(entry, "revision")));
	}

	for (i = 0; i < SP_ARRAY_LEN(keys); i++) {
		entries = spv_get(spec, keys[i]);

		SPV_LIST_FOREACH(entries, entry) {
			if (spv_is_dict(entry) && spv_truthy(spv_get(entry, "standard")))
				add_standard(found, seen, spv_to_str(spv_get(entry, "standard")),
					     text_or_empty(spv_get(entry, "revision")));
		}
	}

	return found;
}

/**
 * @brief Answers workspace_context_is_project_bound() before the workspace exists.
 *
 * @param registered  Whether the project is in the registry.
 * @param spec        Registry entry of the project; may be NULL.
 * @return true for a registered project that declares at least one family.
 */

bool workspace_context_project_bound(bool registered, const sp_val *spec)
{
	return registered && workspace_context_project_families(spec, NULL)->len > 0;
}

/**
 * @brief Builds the workspace of the current session from what the client knows.
 *
 * @param project           Registry name of the project; may be empty.
 * @param spec              Registry entry; NULL reads as an empty one.
 * @param registered        Whether the project is in the registry.
 * @param project_root      Where the tools run; empty reads as ".".
 * @param corpus_root       Tree the corpus indexes; empty reads as the root.
 * @param project_commands  Build and test commands of the tree; may be NULL.
 * @param binding           Engaged standard binding; NULL when none.
 * @return The workspace; NULL with a pending error on failure.
 * @exception OSError when a root cannot be resolved.
 */

struct workspace_context *workspace_context_from_session(
	const char *project, const sp_val *spec, bool registered, const char *project_root,
	const char *corpus_root, const struct project_commands *project_commands,
	const struct workspace_context_binding *binding)
{
	struct workspace_context *self = workspace_context_new();
	sp_val *entries, *entry;
	char *root;

	root = sp_path_realpath(sp_empty(project_root) ? "." : project_root);
	if (!root)
		return NULL;

	self->workspace_id = registered && !sp_empty(project) ? project
							       : sp_cat("adhoc:", root, NULL);
	self->registered = registered;
	self->root = root;
	self->corpus_root = sp_path_realpath(sp_empty(corpus_root) ? root : corpus_root);
	if (!self->corpus_root)
		return NULL;

	self->kind = text_or_empty(spv_get(spec, "kind"));

	if (project_commands) {
		self->build_command = sp_or(project_commands->build, "");
		self->test_command = sp_or(project_commands->test, "");

		if (!sp_empty(project_commands->source))
			self->build_source = project_commands->source;
	}

	if (binding) {
		self->bound_standard = SP_NEW(struct workspace_context_standard);
		self->bound_standard->id = spv_to_str(binding->standard_id);
		self->bound_standard->revision = spv_to_str(binding->revision);
	}

	if (registered) {
		self->standards = declared_standards(spec);
		self->applicability_declarations =
			(int64_t)spv_len(spv_get(spec, "normative_applicability"));
		self->project_families = workspace_context_project_families(spec, NULL);

		entries = spv_get(spec, "corpora");

		SPV_LIST_FOREACH(entries, entry)
			sp_strv_push(self->corpora, spv_to_str(entry));

		entries = spv_get(spec, "normative_checks");

		SPV_LIST_FOREACH(entries, entry) {
			if (spv_is_dict(entry) && spv_truthy(spv_get(entry, "id")))
				sp_strv_push(self->check_bindings,
					     spv_to_str(spv_get(entry, "id")));
		}
	}

	if (self->bound_standard || self->standards->len)
		sp_strv_push(self->families, WORKSPACE_CONTEXT_NORMATIVE);

	return self;
}
