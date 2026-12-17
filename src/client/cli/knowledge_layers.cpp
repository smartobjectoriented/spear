/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The knowledge layers: the harness's, and the project's found upward.
 */

#include <client/cli/knowledge_layers.h>

#include <common/sp_fs.h>

#include <client/cli/chat_settings.h>
#include <client/cli/session_workspace.h>
#include <client/state/state_paths.h>

/* The variables that relocated knowledge before the layers. */

static const char *const removed[] = {
	"SPEAR_RULES_DIR", "SPEAR_SKILLS_DIR", "SPEAR_BENCH_DIR",
	"SPEAR_CONTENT_TREES", "SPEAR_PROJECT_TREES",
};

/**
 * @brief Gives the harness layer: the knowledge directory of this install.
 *
 * @return "<application directory>/knowledge".
 */

const char *knowledge_layers_harness(void)
{
	static const char *dir;

	if (!dir)
		dir = sp_path_join(chat_settings_app_dir(), "knowledge", NULL);

	return dir;
}

/**
 * @brief Finds the nearest project layer above a directory.
 *
 * @param start  The directory the search starts from, itself included.
 * @return "<dir>/spear-private/client/knowledge" for the nearest such
 *         directory at or above start; NULL when there is none.
 */

char *knowledge_layers_find_project(const char *start)
{
	char *dir, *parent;

	if (sp_empty(start))
		return NULL;

	dir = sp_path_realpath(start);

	for (;;) {
		char *candidate = sp_path_join(dir, KNOWLEDGE_LAYERS_PRIVATE, KNOWLEDGE_LAYERS_DIR,
					       NULL);

		if (sp_fs_is_dir(candidate))
			return candidate;

		parent = sp_path_dirname(dir);

		if (sp_streq(parent, dir))
			return NULL;

		dir = parent;
	}
}

/**
 * @brief Gives the layers seen from some directories, lowest first.
 *
 * @param harness  The harness layer.
 * @param starts   Directories searched in turn for a project layer; the
 *                 first that finds one wins. NULL for none.
 * @return The harness layer, then the project layer when there is one that
 *         is not the harness layer itself.
 */

Strv *knowledge_layers_roots_from(const char *harness, const Strv *starts)
{
	Strv *roots = Strv::of(harness, NULL);
	size_t i;

	for (i = 0; starts && i < starts->len; i++) {
		char *project = knowledge_layers_find_project(starts->items[i]);

		if (!project)
			continue;

		if (!sp_streq(sp_path_realpath(project), sp_path_realpath(harness)))
			roots->push(project);

		break;
	}

	return roots;
}

/**
 * @brief Gives the session's layers, lowest first.
 *
 * The project layer is searched from the session's directory, then from its
 * corpus root, then from the current directory. A test program gets the
 * harness layer alone: the trees above a checkout are no test's input.
 *
 * @return As knowledge_layers_roots_from().
 */

Strv *knowledge_layers_roots(void)
{
	Strv *starts = Strv::create();
	const char *cwd;

	if (state_paths_under_test())
		return Strv::of(knowledge_layers_harness(), NULL);

	cwd = sp_fs_getcwd();
	starts->push(sp_or(session_workspace_project_root(), ""));
	starts->push(sp_or(session_workspace_corpus_root(), ""));

	if (cwd)
		starts->push(cwd);
	else
		sp_err_clear();

	return knowledge_layers_roots_from(knowledge_layers_harness(), starts);
}

/**
 * @brief Gives the session's project layer.
 *
 * @return Its path; NULL when the session has none.
 */

const char *knowledge_layers_project(void)
{
	Strv *roots = knowledge_layers_roots();

	return roots->len > 1 ? roots->items[roots->len - 1] : NULL;
}

/**
 * @brief Lists the effective files of one sub-directory across layers.
 *
 * @param roots   The layers, lowest first.
 * @param sub     The sub-directory, such as "rules.d".
 * @param suffix  Only names ending so; NULL or "" for every regular file.
 *                A README is never one of them.
 * @return The paths, one per file name, the highest layer's, sorted by
 *         name; NULL with a pending error when a directory cannot be listed.
 * @exception OSError when a directory exists and cannot be listed.
 */

Strv *knowledge_layers_files(const Strv *roots, const char *sub, const char *suffix)
{
	Map *by_name = Map::create();
	Strv *names, *paths = Strv::create();
	size_t i, j;

	for (i = 0; roots && i < roots->len; i++) {
		char *dir = sp_path_join(roots->items[i], sub, NULL);
		Strv *listed;

		if (!sp_fs_is_dir(dir))
			continue;

		listed = sp_fs_listdir(dir);

		if (!listed)
			return NULL;

		for (j = 0; j < listed->len; j++) {
			const char *name = listed->items[j];
			char *path = sp_path_join(dir, name, NULL);

			if (!sp_empty(suffix) && !sp_endswith(name, suffix))
				continue;

			if (sp_startswith(sp_upper(name), "README") || !sp_fs_is_file(path))
				continue;

			by_name->set(name, path);
		}
	}

	names = Map::keys(by_name);
	names->sort();

	for (i = 0; i < names->len; i++)
		paths->push(static_cast<const char *>(by_name->get(names->items[i])));

	return paths;
}

/**
 * @brief Finds one file across layers.
 *
 * @param roots    The layers, lowest first.
 * @param relpath  Its path relative to a layer.
 * @return The highest layer's file; NULL when no layer has it.
 */

char *knowledge_layers_find(const Strv *roots, const char *relpath)
{
	size_t i;

	for (i = roots ? roots->len : 0; i > 0; i--) {
		char *path = sp_path_join(roots->items[i - 1], relpath, NULL);

		if (sp_fs_is_file(path))
			return path;
	}

	return NULL;
}

/**
 * @brief Gives the directory a layer's relative corpus paths are resolved against.
 *
 * @param root  The layer.
 * @return The directory holding the tree the layer belongs to: the one
 *         holding spear-private for a base or a project, the one holding
 *         the checkout for the harness.
 */

char *knowledge_layers_registry_base(const char *root)
{
	return sp_path_dirname(sp_path_dirname(sp_path_dirname(sp_path_realpath(root))));
}

/**
 * @brief Resolves a declared corpus path against a layer's base.
 *
 * @param path  The path as declared; "~" is expanded.
 * @param base  The layer's base.
 * @return The absolute, normalised path.
 */

static char *resolve_declared(const char *path, const char *base)
{
	char *expanded = sp_path_expanduser(path);

	if (sp_path_isabs(expanded))
		return sp_path_normpath(expanded);

	return sp_path_normpath(sp_path_join(base, expanded, NULL));
}

/**
 * @brief Reads the corpus declarations of the layers, rag/projects.json.
 *
 * A higher layer's entry replaces a lower one's of the same name. An entry is
 * an object as in the corpus registry, or a bare path; a relative path is
 * resolved against knowledge_layers_registry_base(). A file that cannot be
 * read or is not a JSON object is reported once and ignored.
 *
 * @param roots  The layers, lowest first.
 * @return The entries, {name: entry}, every path absolute.
 */

sp_val *knowledge_layers_registry(const Strv *roots)
{
	static Set *reported;
	sp_val *merged = spv_dict();
	size_t i;

	if (!reported)
		reported = Set::create();

	for (i = 0; roots && i < roots->len; i++) {
		char *file = sp_path_join(roots->items[i], KNOWLEDGE_LAYERS_RAG, "projects.json",
					  NULL);
		char *base = knowledge_layers_registry_base(roots->items[i]);
		const char *name;
		sp_val *data, *entry;
		char *text;

		if (!sp_fs_is_file(file))
			continue;

		text = sp_fs_read_text(file);
		data = text ? sp_json_loads(text) : NULL;

		if (!data || !spv_is_dict(data)) {
			sp_err_clear();

			if (!Set::has(reported, file)) {
				Set::add(reported, file);
				sp_eprint("spear: %s is not a readable JSON object; ignored", file);
			}

			continue;
		}

		SPV_DICT_FOREACH(data, name, entry) {
			if (spv_is_str(entry)) {
				spv_set_str(merged, name, resolve_declared(spv_as_str(entry), base));
			} else if (spv_is_dict(entry)) {
				sp_val *spec = spv_copy(entry);
				const sp_val *path = spv_get(spec, "path");

				if (spv_is_str(path))
					spv_set_str(spec, "path",
						    resolve_declared(spv_as_str(path), base));

				spv_set(merged, name, spec);
			}
		}
	}

	return merged;
}

/**
 * @brief Adds the layers' corpus declarations to a registry, under its own entries.
 *
 * An image build reads the machine's registry; a corpus the layers declare
 * and the machine does not name joins it, as it does in a session.
 *
 * @param registry  The registry, {name: entry}, completed in place.
 * @param roots     The layers, lowest first.
 * @return The names added, sorted.
 */

Strv *knowledge_layers_add_declared(sp_val *registry, const Strv *roots)
{
	sp_val *declared = knowledge_layers_registry(roots), *entry;
	Strv *added = Strv::create();
	const char *name;

	SPV_DICT_FOREACH(declared, name, entry) {
		if (spv_has(registry, name))
			continue;

		spv_set(registry, name, entry);
		added->push(name);
	}

	added->sort();

	return added;
}

/**
 * @brief Names the removed variables this environment still sets.
 *
 * @return The names, in a fixed order; empty when none is set.
 */

Strv *knowledge_layers_removed_set(void)
{
	Strv *set = Strv::create();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(removed); i++) {
		if (!sp_empty(sp_env_get(removed[i], NULL)))
			set->push(removed[i]);
	}

	return set;
}

/**
 * @brief Says once, on the standard error stream, that a removed variable is ignored.
 *
 * Nothing is printed when none is set.
 */

void knowledge_layers_notice_removed(void)
{
	static bool said;
	Strv *set;

	if (said)
		return;

	said = true;
	set = knowledge_layers_removed_set();

	if (set->len)
		sp_eprint("spear: %s ignored: knowledge now lives in client/knowledge/ of the "
			  "harness and of spear-private/ (see client/knowledge/README.md)",
			  sp_join(", ", set));
}
