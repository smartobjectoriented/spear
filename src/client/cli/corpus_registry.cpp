/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The corpus registry (projects.json), its discovery and the /corpus commands.
 *
 * No corpus is built in: corpora are declared by whoever owns them, with
 * `/corpus add` or projects.json, and the registry does not care where they
 * came from.
 */

#include <client/cli/corpus_registry.h>

#include <client/cli/chat_settings.h>
#include <client/cli/knowledge_layers.h>
#include <client/cli/terminal_ui.h>
#include <client/context/workspace_context.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_term.h>
#include <client/state/state_paths.h>

#define C_ACCENT TERMINAL_UI_C_ACCENT
#define C_DIM TERMINAL_UI_C_DIM
#define C_ERR TERMINAL_UI_C_ERR
#define C_OK TERMINAL_UI_C_OK
#define C_RST TERMINAL_UI_C_RST
#define C_WARN TERMINAL_UI_C_WARN

static const char *projects_file;
static const char *corpora_root;
static Set *warned;

/* The entries only the knowledge layers declare, as last loaded: name -> JSON. */

static Map *layer_entries;

/*
 * Snapshot trees a build system leaves beside the live ones. Registered,
 * indexed, and never what a question is about.
 */

static const char *const snapshot_suffixes[] = { ".back", ".pristine", ".0" };

static const char *const scan_exts[] = {
	".c", ".h", ".S", ".cpp", ".hpp", ".cc", ".py", ".sh", ".md", ".rst",
	".dts", ".dtsi", ".cfg", ".conf", ".bb", ".inc", ".yaml", ".yml", ".mk",
};

static const char *const scan_skip[] = {
	".git", "build", "out", "tmp", "__pycache__", "node_modules",
};

/**
 * @brief Path of the registry file, projects.json in the configuration directory.
 *
 * @return The path currently in use.
 */

const char *corpus_registry_projects_file(void)
{
	if (!projects_file)
		projects_file = sp_app_config_file("projects.json");

	return projects_file;
}

/**
 * @brief Points the registry at another file.
 *
 * @param path  The file read and written from now on.
 */

void corpus_registry_set_projects_file(const char *path)
{
	projects_file = sp_strdup(path);
}

/**
 * @brief Directory a relative corpus path is rooted at.
 *
 * SPEARKA_CORPUS_ROOT when set, else the repository root. It is a fixed prefix
 * for the registry, distinct from the root of the session's current corpus.
 *
 * @return The directory; "" when there is none.
 */

const char *corpus_registry_corpora_root(void)
{
	if (!corpora_root) {
		const char *named = sp_env_get("SPEARKA_CORPUS_ROOT", NULL);

		corpora_root = sp_empty(named) ? chat_settings_root_dir() : named;

		if (!corpora_root)
			corpora_root = "";
	}

	return corpora_root;
}

/**
 * @brief Absolute path of a registered corpus, honouring the corpora root.
 *
 * @param path  Path as the registry spells it.
 * @return `path` itself when absolute or when there is no corpora root, else
 *         the normalised path under that root.
 */

const char *corpus_registry_resolve_corpus_path(const char *path)
{
	const char *root = corpus_registry_corpora_root();

	if (sp_path_isabs(path) || sp_empty(root))
		return path;

	return sp_path_normpath(sp_path_join(root, path, NULL));
}

/**
 * @brief Tells whether a text ends with one of the snapshot suffixes.
 *
 * @param text  A corpus name or a path.
 * @return Whether it names a snapshot tree.
 */

static bool is_snapshot(const char *text)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(snapshot_suffixes); i++) {
		if (sp_endswith(text, snapshot_suffixes[i]))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether a text is one of the items of a table.
 *
 * @param table  The table.
 * @param len    Its number of items.
 * @param text   The text looked for.
 * @return Whether the table holds it.
 */

static bool in_table(const char *const *table, size_t len, const char *text)
{
	size_t i;

	for (i = 0; i < len; i++) {
		if (sp_streq(table[i], text))
			return true;
	}

	return false;
}

/**
 * @brief Reads the "path" of a registry entry.
 *
 * @param spec  The entry.
 * @return The path; NULL with a pending error on failure.
 * @exception KeyError when the entry has no "path".
 * @exception TypeError when the entry is not a dict or its path not a string.
 */

static const char *spec_path(const sp_val *spec)
{
	const sp_val *path;

	if (!spv_is_dict(spec))
		return static_cast<const char*>(sp_raise(&TypeError, "a registry entry must be an object"));

	if (!spv_has(spec, "path"))
		return static_cast<const char*>(sp_raise(&KeyError, "'path'"));

	path = spv_get(spec, "path");

	if (!spv_is_str(path))
		return static_cast<const char*>(sp_raise(&TypeError, "expected str, bytes or os.PathLike object, not %s",
				path ? "object" : "NoneType"));

	return spv_as_str(path);
}

/**
 * @brief Builds a session spec: the entry with its name first.
 *
 * @param name  The corpus name.
 * @param spec  The registry entry.
 * @return The session spec.
 */

static sp_val *named_spec(const char *name, const sp_val *spec)
{
	sp_val *out = spv_dict_of("name", spv_str(name), NULL);

	spv_update(out, spec);

	return out;
}

/**
 * @brief Builds the entry of a generic corpus.
 *
 * @param path  The tree.
 * @return {"path": path, "kind": "generic"}.
 */

static sp_val *generic_spec(const char *path)
{
	return spv_dict_of("path", spv_str(path), "kind", spv_str("generic"), NULL);
}

/**
 * @brief Lists the items a value gives when iterated.
 *
 * @param v  A list, a str (its characters), a dict (its keys) or None.
 * @return The items as a new list.
 */

static sp_val *items_of(const sp_val *v)
{
	sp_val *out = spv_list(), *item;
	const char *key;

	if (spv_is_list(v)) {
		SPV_LIST_FOREACH(v, item)
			spv_append(out, item);
	} else if (spv_is_str(v)) {
		const char *p = spv_as_str(v);

		while (*p) {
			const char *start = p;

			sp_utf8_next(&p);
			spv_append(out, spv_str(sp_strndup(start, (size_t)(p - start))));
		}
	} else if (spv_is_dict(v)) {
		SPV_DICT_FOREACH(v, key, item)
			spv_append(out, spv_str(key));
	}

	return out;
}

/**
 * @brief Removes the repeated items of a list, keeping first occurrences.
 *
 * @param list  The list.
 * @return A new list without duplicates.
 */

static sp_val *unique_items(const sp_val *list)
{
	sp_val *out = spv_list(), *item;

	SPV_LIST_FOREACH(list, item) {
		if (!spv_contains(out, item))
			spv_append(out, item);
	}

	return out;
}

/**
 * @brief Prints a message on the standard error stream, the first time only.
 *
 * @param message  The message.
 */

static void warn_once(const char *message)
{
	if (!warned)
		warned = Set::create();

	if (Set::add(warned, message))
		sp_eprint("%s", message);
}

/**
 * @brief Reads one registry file.
 *
 * @param path  The file.
 * @return Its content; an empty dict when the file cannot be read, is not
 *         JSON or is not an object. NULL with a pending error on failure.
 * @exception UnicodeDecodeError when the file is not UTF-8.
 */

static sp_val *read_registry(const char *path)
{
	const char *text;
	sp_val *raw;

	text = sp_fs_read_text(path);

	if (!text) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return spv_dict();
	}

	raw = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&JSONDecodeError))
			return NULL;

		sp_err_clear();

		return spv_dict();
	}

	return spv_is_dict(raw) ? raw : spv_dict();
}

/**
 * @brief The machine's registry, when a container reads it beside the image's.
 *
 * The launcher mounts the host's projects.json and names it in
 * SPEARKA_MACHINE_REGISTRY; the trees it declares are mounted at their own
 * paths, so its paths hold inside as on the host.
 *
 * @return The file's path; NULL when none is named or it is the registry itself.
 */

const char *corpus_registry_machine_file(void)
{
	const char *file = sp_env_get("SPEARKA_MACHINE_REGISTRY", NULL);
	const char *real, *registry;

	if (sp_empty(file))
		return NULL;

	real = sp_path_realpath(file);
	registry = sp_path_realpath(corpus_registry_projects_file());
	sp_err_clear();

	if (real && registry && sp_streq(real, registry))
		return NULL;

	return file;
}

/**
 * @brief Rebases a relative path of the machine's registry on the host's corpora root.
 *
 * Inside a container the corpora root is the image's, which is not where the
 * host resolves its own relative entries; the launcher names the host's in
 * SPEARKA_MACHINE_CORPUS_ROOT.
 *
 * @param val  The entry: a legacy path string or a dict.
 * @return The entry, its path absolute when the host's root is known.
 */

static sp_val *machine_entry(const sp_val *val)
{
	const char *root = sp_env_get("SPEARKA_MACHINE_CORPUS_ROOT", NULL);
	const char *path;
	sp_val *out;

	if (spv_is_str(val))
		out = generic_spec(spv_as_str(val));
	else if (spv_is_dict(val))
		out = spv_copy(val);
	else
		return spv_copy(val);

	path = spv_get_str(out, "path");

	if (path && !sp_path_isabs(path) && !sp_empty(root))
		spv_set_str(out, "path", sp_path_normpath(sp_path_join(root, path, NULL)));

	return out;
}

/**
 * @brief Rewrites a registry file in place.
 *
 * Never a temporary file renamed over it: the file can be a single-file bind
 * mount, in a container that cannot replace it, or on the host while a
 * running container binds it and would keep the replaced copy. One write()
 * after the truncation keeps the window short.
 *
 * @param path      The file.
 * @param projects  The content, {name: spec}.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

static int write_registry(const char *path, const sp_val *projects)
{
	if (sp_fs_makedirs(sp_path_dirname(path), 0777, true) < 0)
		return -1;

	return sp_fs_write_text(path, sp_cat(sp_json_dumps_ex(projects, 0, 2), "\n", NULL));
}

/**
 * @brief Overlays what the registry of a mounted source checkout declares.
 *
 * The image's paths, index names and content settings are kept; declared
 * standards replace the entry's, and declared corpus relationships whose
 * targets are registered are attached.
 *
 * @param projects  The projects, {name: spec}, modified in place.
 * @param registry  The host's registry, as SPEARKA_SOURCE_REGISTRY names it.
 * @return 0, or -1 with a pending error.
 */

static int overlay_source(sp_val *projects, const char *registry)
{
	sp_val *local, *spec, *item;
	const char *name;

	local = read_registry(registry);

	if (!local)
		return -1;

	SPV_DICT_FOREACH(projects, name, spec) {
		const sp_val *declared = spv_get(local, name);
		const sp_val *attached, *standards;
		bool usable;

		if (!spv_is_dict(declared))
			continue;

		attached = spv_get(declared, "corpora");
		usable = spv_is_list(attached);

		SPV_LIST_FOREACH(attached, item)
			usable = usable && spv_is_str(item);

		if (usable) {
			sp_val *merged = items_of(spv_get(spec, "corpora"));

			SPV_LIST_FOREACH(attached, item) {
				const char *other = spv_as_str(item);

				if (spv_has(projects, other) && !sp_streq(other, name))
					spv_append(merged, item);
			}

			spv_set(spec, "corpora", unique_items(merged));
		}

		if (!spv_has(declared, "standards"))
			continue;

		standards = spv_get(declared, "standards");
		usable = spv_is_list(standards);

		SPV_LIST_FOREACH(standards, item)
			usable = usable && spv_is_str(item) && !sp_empty(sp_strip(spv_as_str(item)));

		if (usable)
			spv_set(spec, "standards", spv_copy(standards));
	}

	return 0;
}

/**
 * @brief Reads the corpus declarations of the knowledge layers seen from here.
 *
 * The harness layer and the project layer above the current directory; none
 * in a test program, whose registry is its own.
 *
 * @return {name: entry}, every path absolute.
 */

static sp_val *layer_registry(void)
{
	const char *cwd;

	if (state_paths_under_test())
		return spv_dict();

	cwd = sp_fs_getcwd();

	if (!cwd) {
		sp_err_clear();
		cwd = "";
	}

	return knowledge_layers_registry(
		knowledge_layers_roots_from(knowledge_layers_harness(), Strv::of(cwd, NULL)));
}

/**
 * @brief Reads the registry.
 *
 * Tolerates the legacy {name: path} form (read as a generic corpus) and keeps
 * every extra key of an entry. The shipped registry wins over the machine's
 * one on a name, and both over the corpus declarations of the knowledge
 * layers (rag/projects.json), which only add names. Reserved names and
 * unusable families are reported once on the standard error stream and
 * ignored. When SPEARKA_SOURCE_REGISTRY names
 * the registry of a mounted source checkout's host, its declared standards
 * and corpus relationships are overlaid. Every path is returned resolved.
 *
 * @return The projects, {name: spec}; an empty dict when no registry is readable.
 */

sp_val *corpus_registry_load_projects(void)
{
	sp_val *raw, *projects, *val, *spec, *layered;
	const char *own, *name, *source;
	Set *from_layers = Set::create();

	raw = read_registry(corpus_registry_projects_file());

	if (!raw)
		return NULL;

	own = corpus_registry_machine_file();

	/* The shipped registry wins on a name: the machine's only adds. */

	if (own) {
		sp_val *mine = read_registry(own);

		if (!mine)
			return NULL;

		SPV_DICT_FOREACH(mine, name, val) {
			if (!spv_has(raw, name))
				spv_set(raw, name, machine_entry(val));
		}
	}

	layered = layer_registry();

	SPV_DICT_FOREACH(layered, name, val) {
		if (!spv_has(raw, name)) {
			spv_set(raw, name, val);
			Set::add(from_layers, name);
		}
	}

	projects = spv_dict();

	SPV_DICT_FOREACH(raw, name, val) {
		/*
		 * A name that reads as a family in a scope ("family:x") is
		 * refused here, where the registry is read, rather than
		 * silently matching every rule written for that family.
		 */

		if (WorkspaceContext::reserved_project_id(name)) {
			warn_once(sp_fmt("projects.json: '%s' is not a usable project name "
					 "(names starting with '%s' are reserved for "
					 "project families); the entry is ignored",
					 name, WORKSPACE_CONTEXT_FAMILY_PREFIX));
			continue;
		}

		if (spv_is_str(val)) {
			spv_set(projects, name, generic_spec(spv_as_str(val)));
			continue;
		}

		if (!spv_is_dict(val))
			return static_cast<sp_val*>(sp_raise(&TypeError, "projects.json: '%s' is neither a path nor an "
					"object", name));

		{
			Strv *bad = NULL;

			WorkspaceContext::get_project_families(val, &bad);

			if (bad && bad->len)
				warn_once(sp_fmt("projects.json: '%s' declares unusable families "
						 "%s (lower-case names, no ':'); they are ignored",
						 name, sp_join(", ", bad)));
		}

		spec = spv_copy(val);

		if (!spv_has(spec, "kind"))
			spv_set_str(spec, "kind", "generic");

		spv_set(projects, name, spec);
	}

	/*
	 * The host of a mounted source checkout can carry newer, explicit
	 * per-project normative scope than the baked image.
	 */

	source = sp_env_get("SPEARKA_SOURCE_REGISTRY", NULL);

	if (!sp_empty(source) && overlay_source(projects, source) < 0)
		return NULL;

	SPV_DICT_FOREACH(projects, name, spec) {
		const char *path = spec_path(spec);

		if (!path)
			return NULL;

		spv_set_str(spec, "path", corpus_registry_resolve_corpus_path(path));
	}

	/* Remembered so that saving the registry does not copy them into it. */

	layer_entries = Map::create();

	SPV_DICT_FOREACH(projects, name, spec) {
		if (Set::has(from_layers, name))
			layer_entries->set(name, sp_json_dumps_ex(spec, 0, 0));
	}

	return projects;
}

/**
 * @brief Leaves out the entries the knowledge layers declare and nobody changed.
 *
 * @param projects  The projects to save, {name: spec}.
 * @return A copy without them.
 */

static sp_val *without_layer_entries(const sp_val *projects)
{
	sp_val *kept = spv_dict(), *spec;
	const char *name;

	SPV_DICT_FOREACH(projects, name, spec) {
		const char *loaded = layer_entries ? static_cast<const char *>(layer_entries->get(name)) :
						     NULL;

		if (loaded && sp_streq(loaded, sp_json_dumps_ex(spec, 0, 0)))
			continue;

		spv_set(kept, name, spec);
	}

	return kept;
}

/**
 * @brief Writes the corpora of the machine's registry beside a shipped one.
 *
 * The image's names are not the session's to write: an entry of the machine's
 * registry they shadow is kept as it is, and every other name is the
 * session's, in the machine's order first.
 *
 * @param file      The machine's registry.
 * @param shipped   The image's registry, {name: entry}.
 * @param projects  The projects, {name: spec}.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

static int save_machine(const char *file, const sp_val *shipped, const sp_val *projects)
{
	sp_val *mine = read_registry(file), *out = spv_dict(), *val;
	const char *name;

	if (!mine)
		return -1;

	SPV_DICT_FOREACH(mine, name, val) {
		if (spv_has(shipped, name))
			spv_set(out, name, val);
		else if (spv_has(projects, name))
			spv_set(out, name, spv_get(projects, name));
	}

	SPV_DICT_FOREACH(projects, name, val) {
		if (!spv_has(shipped, name) && !spv_has(out, name))
			spv_set(out, name, val);
	}

	return write_registry(file, out);
}

/**
 * @brief Writes the registry.
 *
 * With a machine's registry beside the image's (corpus_registry_machine_file()),
 * the names the image does not declare go there and the image's file is left
 * alone. Otherwise the registry file itself is written. An entry the
 * knowledge layers declare is written only once changed.
 *
 * @param projects  The projects, {name: spec}.
 * @return 0, or -1 with a pending error.
 * @exception SystemExit when the file cannot be written; its message says
 *            where a corpus has to be registered instead.
 */

int corpus_registry_save_projects(const sp_val *projects)
{
	const char *file = corpus_registry_projects_file();
	const char *machine = corpus_registry_machine_file();
	const char *why, *message;
	sp_val *shipped;
	int rc;

	projects = without_layer_entries(projects);

	if (machine) {
		shipped = read_registry(file);

		if (!shipped)
			return -1;

		rc = save_machine(machine, shipped, projects);
	} else {
		rc = write_registry(file, projects);
	}

	if (rc == 0)
		return 0;

	if (!sp_err_is(&OSError))
		return -1;

	why = sp_strdup(sp_err_msg());
	sp_err_clear();

	/*
	 * In a container the registry is the image's. A corpus is declared in
	 * the machine's registry on the host, which the launcher mounts.
	 */

	message = sp_fmt("cannot write the corpus registry (%s): %s\n"
			 "Declare the corpus on the host (spearka-chat corpus add NAME PATH) "
			 "and start spearka again: it mounts the trees of that registry. A "
			 "one-off tree can be reached with --corpora instead.",
			 machine ? machine : file, why);
	sp_raise_with(&SystemExit, spv_str(message), "%s", message);

	return -1;
}

/**
 * @brief Resolves a directory argument, the current one standing for NULL.
 *
 * @param cwd  The directory, or NULL or "".
 * @return Its canonical path; NULL with a pending error on failure.
 */

static const char *real_cwd(const char *cwd)
{
	if (sp_empty(cwd)) {
		cwd = sp_fs_getcwd();

		if (!cwd)
			return NULL;
	}

	return sp_path_realpath(cwd);
}

/**
 * @brief Names a directory by the registered path of the tree it is in.
 *
 * A container may bind one tree twice, where the image knows it and where the
 * host has it, so that an editor's paths hold: both are the same directory.
 *
 * @param projects  The projects, {name: spec}.
 * @param cwd       Resolved path of the directory.
 * @return The path under a registered tree; cwd itself when it is already
 *         under one, or under none.
 */

static const char *registered_path(const sp_val *projects, const char *cwd)
{
	const char *name, *dir, *up;
	sp_val *spec;

	SPV_DICT_FOREACH(projects, name, spec) {
		const char *p = spv_str_or(spv_get(spec, "path"), "");

		if (!*p)
			continue;

		p = sp_path_realpath(p);

		if (sp_streq(cwd, p) || sp_startswith(cwd, sp_cat(p, "/", NULL)))
			return cwd;
	}

	for (dir = cwd; !sp_streq(dir, "/"); dir = up) {
		SPV_DICT_FOREACH(projects, name, spec) {
			const char *p = spv_str_or(spv_get(spec, "path"), "");

			(void)name;

			if (*p && sp_fs_samefile(dir, p))
				return sp_cat(sp_path_realpath(p), cwd + strlen(dir), NULL);

			/* A tree this machine does not have. */

			sp_err_clear();
		}

		up = sp_path_dirname(dir);

		if (sp_streq(up, dir))
			break;
	}

	return cwd;
}

/**
 * @brief Finds the project whose tree contains a directory.
 *
 * @param projects  The projects, {name: spec}.
 * @param cwd       Directory to locate; NULL for the current one.
 * @return The project's name, or NULL when the directory is in no project.
 *         NULL is also the failure value: test sp_err().
 * @exception KeyError when an entry has no "path".
 */

const char *corpus_registry_detect_project(const sp_val *projects, const char *cwd)
{
	const char *best = NULL, *name;
	sp_val *spec;

	cwd = real_cwd(cwd);

	if (!cwd)
		return NULL;

	cwd = registered_path(projects, cwd);

	SPV_DICT_FOREACH(projects, name, spec) {
		const char *path = spec_path(spec), *p;

		if (!path)
			return NULL;

		p = sp_path_realpath(path);

		if (!sp_streq(cwd, p) && !sp_startswith(cwd, sp_cat(p, "/", NULL)))
			continue;

		if (!best || sp_cplen(p) > sp_cplen(spv_get_str(spv_get(projects, best), "path")))
			best = name;
	}

	return best;
}

/**
 * @brief Lists every registered corpus sitting under a directory.
 *
 * Snapshot trees a build system leaves beside the live ones (".back",
 * ".pristine", ".0") are left out.
 *
 * @param projects  The projects, {name: spec}.
 * @param cwd       Directory to look under; NULL for the current one.
 * @return name -> resolved path (const char *), in registry order.
 */

Map *corpus_registry_corpora_below(const sp_val *projects, const char *cwd)
{
	Map *found = Map::create();
	const char *name, *prefix;
	sp_val *spec;

	cwd = real_cwd(cwd);

	if (!cwd)
		return found;

	prefix = sp_cat(cwd, "/", NULL);

	SPV_DICT_FOREACH(projects, name, spec) {
		const char *path = sp_path_realpath(spv_str_or(spv_get(spec, "path"), ""));

		if (sp_streq(path, cwd) || !sp_startswith(path, prefix))
			continue;

		if (is_snapshot(name) || is_snapshot(path))
			continue;

		found->set(name, (void *)path);
	}

	return found;
}

/**
 * @brief Running state of a count of indexable files.
 */

struct scan_state {
	int64_t count; /**< Indexable files seen so far. */
	int64_t cap;   /**< Count past which the walk stops. */
	bool capped;   /**< Whether the walk stopped early. */
};

/**
 * @brief Counts the indexable files of one directory and prunes the skipped ones.
 *
 * @param ctx    The struct scan_state of the walk.
 * @param entry  The directory visited.
 * @return 1 once the cap is passed, which stops the walk; else 0.
 */

static int scan_visit(void *ctx, struct sp_walk_entry *entry)
{
	struct scan_state *state = static_cast<struct scan_state*>(ctx);
	Strv *kept = Strv::create();
	size_t i;

	for (i = 0; i < entry->dirnames->len; i++) {
		if (!in_table(scan_skip, SP_ARRAY_LEN(scan_skip), entry->dirnames->items[i]))
			kept->push(entry->dirnames->items[i]);
	}

	*entry->dirnames = *kept;

	for (i = 0; i < entry->filenames->len; i++) {
		const char *file = entry->filenames->items[i];
		char *ext;

		sp_path_splitext(file, NULL, &ext);

		if (sp_streq(file, "Makefile") || sp_streq(file, "Kconfig") ||
		    sp_streq(file, "CMakeLists.txt") ||
		    in_table(scan_exts, SP_ARRAY_LEN(scan_exts), ext))
			state->count++;
	}

	if (state->count > state->cap) {
		state->capped = true;

		return 1;
	}

	return 0;
}

/**
 * @brief Counts the indexable files of a tree, up to a cap.
 *
 * When the walk stops early the count is a floor and not a count, which
 * matters in what the split prints: it is the number a reader uses to decide
 * whether the tree fits in one index.
 *
 * @param path    The tree.
 * @param cap     Count past which the walk stops.
 * @param capped  Receives whether the walk stopped early.
 * @return The files counted; -1 with a pending error on failure.
 */

static int64_t scan_count(const char *path, int64_t cap, bool *capped)
{
	struct scan_state state = { .cap = cap };

	if (sp_fs_walk_each(path, false, scan_visit, &state) < 0)
		return -1;

	*capped = state.capped;

	return state.count;
}

/**
 * @brief Lists the sub-trees of a directory big enough to deserve their own corpus.
 *
 * An already registered tree is reported without being counted. Snapshot
 * directories and build output are skipped.
 *
 * @param path       Directory whose children are examined.
 * @param projects   The projects, {name: spec}.
 * @param min_files  Indexable files a child must reach (300 by default).
 * @return The components (struct corpus_registry_component *), sorted by
 *         name; NULL with a pending error on failure.
 * @exception OSError when `path` cannot be listed.
 * @exception KeyError when an entry has no "path".
 */

Vec *corpus_registry_workspace_components(const char *path, const sp_val *projects,
						    int64_t min_files)
{
	Map *known = Map::create();
	Vec *comps = Vec::create();
	Strv *subs;
	const char *name;
	sp_val *spec;
	size_t i;

	SPV_DICT_FOREACH(projects, name, spec) {
		const char *tree = spec_path(spec);

		if (!tree)
			return NULL;

		known->set(sp_path_realpath(tree), (void *)name);
	}

	subs = sp_fs_listdir(path);

	if (!subs)
		return NULL;

	subs->sort();

	for (i = 0; i < subs->len; i++) {
		const char *sub = subs->items[i];
		const char *p = sp_path_join(path, sub, NULL);
		struct corpus_registry_component *comp;
		const char *rp, *owner;
		bool capped = false;
		int64_t n;

		if (!sp_fs_is_dir(p) || in_table(scan_skip, SP_ARRAY_LEN(scan_skip), sub))
			continue;

		/*
		 * A snapshot a build system left beside the live tree is not a
		 * component: offering it only doubles what gets indexed.
		 */

		if (is_snapshot(sub))
			continue;

		rp = sp_path_realpath(p);
		owner = static_cast<const char*>(known->get(rp));

		if (!sp_empty(owner)) {
			comp = SP_NEW(struct corpus_registry_component);
			comp->name = sub;
			comp->path = rp;
			comp->registered_as = owner;
			comps->push(comp);
			continue;
		}

		n = scan_count(p, 20000, &capped);

		if (n < 0)
			return NULL;

		if (n >= min_files) {
			comp = SP_NEW(struct corpus_registry_component);
			comp->name = sub;
			comp->path = rp;
			comp->files = capped ? sp_fmt("%lld+", (long long)n) : sp_int_str(n);
			comps->push(comp);
		}
	}

	return comps;
}

/**
 * @brief Reads the operator's answer to a question of the split offer.
 *
 * @param answer  Receives the line; NULL when the input ended or was interrupted.
 * @return 0, or -1 with a pending error.
 */

static int ask_operator(const char **answer)
{
	*answer = sp_term_input("  ");

	if (*answer)
		return 0;

	if (!sp_err_is(&EOFError) && !sp_err_is(&KeyboardInterrupt))
		return -1;

	sp_err_clear();

	return 0;
}

/**
 * @brief Offers to register each big sub-tree of an unregistered directory as a corpus.
 *
 * Asks on the terminal, so it does nothing when the standard input is not
 * one, in a virtual environment root, or with fewer than two components.
 * Accepting saves the registry and asks which corpus to open now.
 *
 * @param path       The unregistered directory.
 * @param projects   The projects, {name: spec}.
 * @param min_files  Indexable files a component must reach (300 by default).
 * @return The chosen session spec; NULL to fall through to an ad hoc corpus.
 *         NULL is also the failure value: test sp_err().
 * @exception SystemExit when the registry cannot be written.
 * @exception OSError when `path` cannot be listed.
 */

sp_val *corpus_registry_offer_workspace_split(const char *path, const sp_val *projects,
					      int64_t min_files)
{
	Vec *all, *comps = Vec::create();
	Strv *names = Strv::create();
	const char *answer, *ans, *base;
	sp_val *reg;
	int64_t pick;
	size_t i;

	if (!sp_term_isatty(STDIN_FILENO))
		return NULL;

	/*
	 * A virtual environment root is not a multi-component workspace: its
	 * lib/ and lib64/ are installed packages, and offering to index them
	 * as corpora is noise.
	 */

	if (sp_fs_exists(sp_path_join(path, "pyvenv.cfg", NULL)))
		return NULL;

	all = corpus_registry_workspace_components(path, projects, min_files);

	if (!all)
		return NULL;

	for (i = 0; i < all->len; i++) {
		if (!SP_VEC_AT(struct corpus_registry_component, all, i)->registered_as)
			comps->push(all->items[i]);
	}

	if (comps->len < 2)
		return NULL;

	sp_print("%sThis looks like a multi-component workspace (%zu big sub-trees):%s",
		 C_WARN, comps->len, C_RST);

	for (i = 0; i < comps->len; i++) {
		const struct corpus_registry_component *comp = static_cast<const struct corpus_registry_component*>(comps->items[i]);

		sp_print("  %s·%s %s (%s files)", C_DIM, C_RST, comp->name, comp->files);
	}

	sp_print("Register each as its own corpus (recommended — keeps indexes focused)?");
	sp_print("  %s❯%s 1. Yes, register them %s(Enter)%s", C_ACCENT, C_RST, C_DIM, C_RST);
	sp_print("    2. No, index this whole directory as one");

	if (ask_operator(&answer) < 0 || !answer)
		return NULL;

	ans = sp_lower(sp_strip(answer));

	if (!(Strv::of("", "1", "o", "y", "oui", "yes", NULL))->contains(ans))
		return NULL;

	base = sp_path_basename(sp_rstrip_chars(path, "/"));
	reg = corpus_registry_load_projects();

	if (!reg)
		return NULL;

	for (i = 0; i < comps->len; i++) {
		const struct corpus_registry_component *comp = static_cast<const struct corpus_registry_component*>(comps->items[i]);
		const char *name = comp->name;

		if (spv_has(reg, name))
			name = sp_fmt("%s-%s", base, comp->name);

		spv_set(reg, name, generic_spec(comp->path));
		names->push(name);
	}

	if (corpus_registry_save_projects(reg) < 0)
		return NULL;

	sp_print("%sRegistered: %s%s", C_OK, sp_join(", ", names), C_RST);
	sp_print("Which one now? (number, or Enter to pick later)");

	for (i = 0; i < names->len; i++)
		sp_print("  %zu. %s", i + 1, names->items[i]);

	if (ask_operator(&answer) < 0)
		return NULL;

	answer = sp_strip(sp_or(answer, ""));

	if (sp_isdigit(answer) && sp_parse_int(answer, &pick) && pick >= 1 &&
	    pick <= (int64_t)names->len) {
		const char *name = names->items[pick - 1];

		return named_spec(name, spv_get(reg, name));
	}

	return NULL;
}

/**
 * @brief Builds the session spec of a directory that holds registered corpora.
 *
 * The corpora found below are discovered, not declared: they are listed under
 * both "corpora" and "auto_corpora", so retrieval selects them per question.
 *
 * @param path   The umbrella directory.
 * @param below  name -> path of the corpora under it, as corpora_below gives.
 * @return The spec, named "workspace:<base name>".
 */

sp_val *corpus_registry_umbrella_spec(const char *path, const Map *below)
{
	Strv *names = (Map::keys(below))->sorted();

	path = sp_path_realpath(path);

	/*
	 * Discovered, not declared. Declared federations and shared corpora
	 * are a deliberate choice and stay attached every turn; these are
	 * whatever happened to be registered under the directory, so they are
	 * selected per question instead.
	 */

	return spv_dict_of("name", spv_str(sp_cat("workspace:",
						  sp_or(sp_path_basename(path), "root"), NULL)),
			   "path", spv_str(path), "kind", spv_str("generic"),
			   "corpora", spv_from_strv(names),
			   "auto_corpora", spv_from_strv(names), NULL);
}

/**
 * @brief Tells whether a corpus leaves a directory of its tree out of its index.
 *
 * True under one of the spec's path exclusions, or when a bare excluded name
 * is one of the directory's path components.
 *
 * @param spec  The corpus entry.
 * @param path  A directory inside its tree.
 * @return Whether the directory is excluded. False is also the failure
 *         value: test sp_err().
 * @exception KeyError when the spec has no "path".
 */

bool corpus_registry_excludes_path(const sp_val *spec, const char *path)
{
	const char *root = spec_path(spec), *rel;
	Strv *parts;
	sp_val *item;

	if (!root)
		return false;

	rel = sp_path_relpath(sp_path_realpath(path), sp_path_realpath(root));

	if (!rel)
		return false;

	parts = sp_split(rel, "/");

	SPV_LIST_FOREACH(spv_get(spec, "exclude"), item) {
		const char *e = spv_as_str(item);

		if (!e)
			continue;

		if (sp_contains(e, "/")) {
			e = sp_path_normpath(e);

			if (sp_streq(rel, e) || sp_startswith(rel, sp_cat(e, "/", NULL)))
				return true;
		} else if (parts->contains(e)) {
			return true;
		}
	}

	return false;
}

/**
 * @brief Determines the corpus a session launched in a directory works on.
 *
 * The startup rules without their questions: the corpus rooted there, else an
 * umbrella over the corpora below, else the enclosing corpus unless it
 * excludes the directory, else an ad hoc corpus.
 *
 * @param path      The directory.
 * @param projects  The projects, {name: spec}; NULL to read the registry.
 * @return The session spec; NULL with a pending error on failure.
 * @exception KeyError when an entry has no "path".
 */

sp_val *corpus_registry_corpus_at(const char *path, const sp_val *projects)
{
	Map *below;
	const char *found;

	if (!projects) {
		projects = corpus_registry_load_projects();

		if (!projects)
			return NULL;
	}

	path = registered_path(projects, sp_path_realpath(path));
	found = corpus_registry_detect_project(projects, path);

	if (sp_err())
		return NULL;

	if (found &&
	    sp_streq(sp_path_realpath(spv_get_str(spv_get(projects, found), "path")), path))
		return named_spec(found, spv_get(projects, found));

	below = corpus_registry_corpora_below(projects, path);

	if (below->len)
		return corpus_registry_umbrella_spec(path, below);

	if (found) {
		bool excluded = corpus_registry_excludes_path(spv_get(projects, found), path);

		if (sp_err())
			return NULL;

		if (!excluded)
			return named_spec(found, spv_get(projects, found));
	}

	return spv_dict_of("name", spv_str(sp_cat("adhoc:", sp_or(sp_path_basename(path), "root"),
						  NULL)),
			   "path", spv_str(path), "kind", spv_str("generic"), NULL);
}

/**
 * @brief Builds the ad hoc session spec of the current directory.
 *
 * @param cwd       The current directory, as the system names it.
 * @param fallback  Base name used when the directory has none (the root);
 *                  NULL keeps it empty.
 * @return The spec, named "adhoc:<base name>".
 */

static sp_val *adhoc_cwd_spec(const char *cwd, const char *fallback)
{
	const char *base = sp_path_basename(sp_rstrip_chars(cwd, "/"));

	if (!*base && fallback)
		base = fallback;

	return spv_dict_of("name", spv_str(sp_cat("adhoc:", base, NULL)),
			   "path", spv_str(cwd), "kind", spv_str("generic"), NULL);
}

/**
 * @brief Chooses the session's corpus from the command line and the current directory.
 *
 * In order: --here forces an ad hoc corpus on the current directory;
 * --corpus, --project or --checkout force a registered one; a current
 * directory inside a registered corpus uses it; one above registered corpora
 * becomes an umbrella; anything else is ad hoc, after offering a workspace
 * split on a terminal. Reads the arguments of the running process.
 *
 * @return The session spec; NULL with a pending error on failure.
 * @exception SystemExit with status 1 when the named corpus is not registered.
 */

sp_val *corpus_registry_resolve_project_at_startup(void)
{
	static const char *const forcing[] = { "--corpus", "--project", "--checkout" };
	const Strv *argv = chat_settings_argv();
	sp_val *projects, *split;
	Map *below;
	const char *found, *cwd;
	size_t i;

	projects = corpus_registry_load_projects();

	if (!projects)
		return NULL;

	cwd = sp_fs_getcwd();

	if (!cwd)
		return NULL;

	if (argv->contains("--here")) {
		split = corpus_registry_offer_workspace_split(sp_path_realpath(cwd), projects, 300);

		if (sp_err())
			return NULL;

		return split ? split : adhoc_cwd_spec(cwd, NULL);
	}

	/* --corpus (and the --project/--checkout aliases) forces a registered corpus */

	for (i = 0; i < SP_ARRAY_LEN(forcing); i++) {
		ssize_t at = Strv::index(argv, forcing[i]);
		const char *name;

		if (at < 0)
			continue;

		name = Strv::at(argv, at + 1);

		if ((size_t)at + 1 < argv->len && spv_has(projects, name))
			return named_spec(name, spv_get(projects, name));

		sp_print("%sUnknown corpus (registered: %s)%s", C_ERR,
			 sp_or(sp_join(", ", spv_keys(projects)), "none"), C_RST);

		return static_cast<sp_val*>(sp_raise_with(&SystemExit, spv_int(1), "%s", ""));
	}

	/*
	 * The current directory inside a registered corpus uses it. Same rule
	 * as /cd: a directory the corpus excludes is not part of it.
	 */

	found = corpus_registry_detect_project(projects, NULL);

	if (sp_err())
		return NULL;

	if (found) {
		const sp_val *spec = spv_get(projects, found);
		const char *here = sp_path_realpath(cwd);
		bool excluded = false;

		if (!sp_streq(sp_path_realpath(spv_get_str(spec, "path")), here)) {
			excluded = corpus_registry_excludes_path(spec, here);

			if (sp_err())
				return NULL;
		}

		if (!excluded)
			return named_spec(found, spec);
	}

	/*
	 * The current directory above registered corpora makes an umbrella
	 * session: tools stay here, and every part below is federated.
	 */

	below = corpus_registry_corpora_below(projects, NULL);

	if (below->len) {
		sp_print("%s  ⎿  %zu registered corpora sit under this directory (%s) — tools "
			 "run here, retrieval spans them. --corpus <name> narrows to one.%s",
			 C_DIM, below->len, sp_join(", ", (Map::keys(below))->sorted()),
			 C_RST);

		return corpus_registry_umbrella_spec(cwd, below);
	}

	/*
	 * Outside any corpus the session is ad hoc on the current directory,
	 * after offering a split if it is a big multi-component workspace.
	 */

	if (sp_term_isatty(STDIN_FILENO)) {
		split = corpus_registry_offer_workspace_split(sp_path_realpath(cwd), projects, 300);

		if (sp_err())
			return NULL;

		if (split)
			return split;
	}

	/* The root directory has no base name: the session is "adhoc:cwd". */

	return adhoc_cwd_spec(cwd, "cwd");
}

/**
 * @brief Saves the registry without taking the session down.
 *
 * A read-only registry ends a one-shot program; inside a chat loop a
 * mistyped command must not take the whole conversation with it.
 *
 * @param projects  The projects, {name: spec}.
 * @param error     Receives the refusal's message, or NULL when saved.
 * @return 0, or -1 with a pending error other than the refusal.
 */

static int save_registry(const sp_val *projects, const char **error)
{
	*error = NULL;

	if (corpus_registry_save_projects(projects) == 0)
		return 0;

	if (!sp_err_is(&SystemExit))
		return -1;

	*error = sp_strdup(sp_err_msg());
	sp_err_clear();

	return 0;
}

/**
 * @brief Resolves a path the operator typed.
 *
 * @param path  The path, possibly starting with "~".
 * @return Its canonical form.
 */

static const char *typed_path(const char *path)
{
	return sp_path_realpath(sp_path_expanduser(path));
}

/**
 * @brief Tells why a tree cannot go into the machine's registry from here.
 *
 * Inside a container only the trees the launcher binds at their own path
 * (SPEARKA_HOST_TREES, colon-separated) are where the host has them; the rest
 * exists in this container only.
 *
 * @param path  The tree, canonical.
 * @return NULL when it can be registered, else the reason to show.
 */

static const char *not_on_host(const char *path)
{
	const char *listed = sp_env_get("SPEARKA_HOST_TREES", NULL);
	Strv *trees;
	size_t i;

	if (!corpus_registry_machine_file() || listed == NULL)
		return NULL;

	trees = sp_split(listed, ":");

	for (i = 0; i < trees->len; i++) {
		const char *tree = trees->items[i];

		if (!sp_empty(tree) &&
		    (sp_streq(path, tree) || sp_startswith(path, sp_cat(sp_rstrip_chars(tree, "/"), "/", NULL))))
			return NULL;
	}

	return sp_fmt("%s is not a tree of the host mounted at its own path: the machine's "
		      "registry would name a place the host does not have. Declare the tree "
		      "on the host (spearka-chat corpus add NAME PATH) and start spearka again.",
		      path);
}

/**
 * @brief Runs `add`: registers a tree under a name.
 *
 * @param projects  The projects, {name: spec}, modified in place.
 * @param rest      The positional arguments: the name, then an optional path.
 * @param flags     The flags without a value.
 * @param opts      The valued options, keyed without their dashes.
 * @return The text to show; NULL with a pending error on failure.
 */

static char *command_add(sp_val *projects, const Strv *rest,
			 const Strv *flags, const sp_val *opts)
{
	static const char *const plain[] = { "indexer", "prompt_file" };
	static const char *const family[][2] = {
		{ "family", "families" }, { "share_family", "shared_families" },
	};
	const char *name = rest->items[0], *path, *error;
	const sp_val *known;
	sp_val *spec;
	size_t i;

	/*
	 * A corpus name is not a path: typed with a slash, the first argument
	 * would be registered as a name pointing at the current directory.
	 */

	if (!Re::fullmatch_p(CORPUS_REGISTRY_CORPUS_NAME_RE, 0, name)) {
		const char *hint = "";

		if (sp_fs_is_dir(typed_path(name)))
			hint = sp_fmt(" You gave a path: `add %s %s` registers that tree instead.",
				      sp_or(sp_path_basename(sp_rstrip_chars(name, "/")), "name"),
				      name);

		return sp_fmt("'%s' is not a corpus name — a name goes into "
			      "`--corpus <name>` and into the banner, so it holds "
			      "letters, digits and . _ + - only.%s", name, hint);
	}

	if (rest->len > 1) {
		path = typed_path(rest->items[1]);
	} else {
		const char *cwd = sp_fs_getcwd();

		if (!cwd)
			return NULL;

		path = typed_path(cwd);
	}

	if (!sp_fs_is_dir(path)) {
		if (corpus_registry_machine_file())
			return sp_fmt("not a directory in this container: %s. A tree of the host "
				      "is mounted once it is declared there (spearka-chat corpus add "
				      "NAME PATH on the host) and spearka is started again.", path);

		return sp_fmt("not a directory: %s", path);
	}

	error = not_on_host(path);

	if (error)
		return sp_strdup(error);

	known = spv_get(projects, name);

	if (spv_truthy(known)) {
		const char *old = spec_path(known);

		if (!old)
			return NULL;

		if (!sp_streq(sp_path_realpath(old), path))
			return sp_fmt("'%s' already points at %s — remove it first "
				      "(/corpus rm %s)", name, old, name);
	}

	/*
	 * Re-registering the same tree must not drop what was declared about
	 * it: exclude, collection and include_build are hand-written.
	 */

	spec = spv_truthy(known) ? spv_copy(known) : spv_dict();
	spv_set_str(spec, "path", path);

	if (spv_truthy(spv_get(opts, "kind")))
		spv_set(spec, "kind", spv_get(opts, "kind"));
	else if (!spv_has(spec, "kind"))
		spv_set_str(spec, "kind", "generic");

	for (i = 0; i < SP_ARRAY_LEN(plain); i++) {
		if (spv_truthy(spv_get(opts, plain[i])))
			spv_set(spec, plain[i], spv_get(opts, plain[i]));
	}

	if (spv_has(opts, "collection")) {
		const char *collection = spv_get_str(opts, "collection");

		if (!Re::fullmatch_p("[A-Za-z0-9][A-Za-z0-9_.-]{2,62}", 0, collection))
			return sp_strdup("invalid collection name");

		spv_set_str(spec, "collection", collection);
	}

	for (i = 0; i < SP_ARRAY_LEN(family); i++) {
		const char *option = family[i][0], *key = family[i][1];
		Strv *values, *previous, *bad = NULL;
		const char *given;

		if (!spv_has(opts, option))
			continue;

		given = spv_get_str(opts, option);
		values = WorkspaceContext::get_project_families(
			spv_dict_of("families", spv_from_strv(sp_split(given, ",")), NULL), &bad);

		if ((bad && bad->len) || !values->len)
			return sp_cat("invalid project family: ", given, NULL);

		previous = WorkspaceContext::get_project_families(
			spv_dict_of("families", spv_get(spec, key), NULL), NULL);
		previous->extend(values);
		spv_set(spec, key, spv_from_strv(Strv::unique(previous)));
	}

	if (spv_has(opts, "exclude")) {
		Strv *values = sp_split(spv_get_str(opts, "exclude"), ",");
		sp_val *merged = items_of(spv_get(spec, "exclude"));

		/*
		 * Keep deliberate index exclusions when a registered corpus is
		 * reused in a new deployment. These are retrieval settings only.
		 */

		for (i = 0; i < values->len; i++) {
			const char *v = sp_strip(values->items[i]);

			if (sp_empty(v) || sp_path_isabs(v) ||
			    sp_split(v, "/")->contains("..") ||
			    sp_streq(sp_path_normpath(v), "."))
				return sp_strdup("invalid corpus exclusion (use relative paths)");

			spv_append(merged, spv_str(v));
		}

		spv_set(spec, "exclude", unique_items(merged));
	}

	if (flags->contains("--autoindex"))
		spv_set_bool(spec, "autoindex", true);

	if (flags->contains("--public"))
		spv_set_bool(spec, "public", true);

	spv_set(projects, name, spec);

	if (save_registry(projects, &error) < 0)
		return NULL;

	if (!sp_empty(error))
		return sp_strdup(error);

	return sp_fmt("registered '%s' (%s) -> %s\n"
		      "  index it:  spearka-chat --corpus %s   then /reindex\n"
		      "  a tree inside another corpus is excluded from it on the "
		      "next /reindex", name, spv_to_str(spv_get(spec, "kind")), path, name);
}

/**
 * @brief Runs `scan`: registers the big sub-trees of a directory.
 *
 * @param projects  The projects, {name: spec}, modified in place.
 * @param rest      The positional arguments: an optional directory.
 * @param opts      The valued options, keyed without their dashes.
 * @return The text to show; NULL with a pending error on failure.
 */

static char *command_scan(sp_val *projects, const Strv *rest, const sp_val *opts)
{
	Strv *lines = Strv::create(), *added = Strv::create();
	const char *root, *base, *error;
	Vec *comps;
	int64_t mn = 300;
	size_t i;

	if (rest->len) {
		root = typed_path(rest->items[0]);
	} else {
		const char *cwd = sp_fs_getcwd();

		if (!cwd)
			return NULL;

		root = typed_path(cwd);
	}

	if (spv_has(opts, "min") && !sp_parse_int(spv_get_str(opts, "min"), &mn))
		return sp_strdup(CORPUS_REGISTRY_CORPUS_USAGE);

	if (!sp_fs_is_dir(root))
		return sp_fmt("not a directory: %s", root);

	comps = corpus_registry_workspace_components(root, projects, mn);

	if (!comps)
		return NULL;

	if (!comps->len)
		return sp_fmt("no component of %s reaches %lld indexable files", root,
			      (long long)mn);

	base = sp_path_basename(sp_rstrip_chars(root, "/"));
	lines->push(sp_fmt("Scanning %s (components with >= %lld indexable files):",
				   root, (long long)mn));

	for (i = 0; i < comps->len; i++) {
		const struct corpus_registry_component *comp = static_cast<const struct corpus_registry_component*>(comps->items[i]);
		const char *new_name = comp->name;

		if (!sp_empty(comp->registered_as)) {
			lines->push(sp_fmt("  %s  %s already: %s", sp_rjust("", 8, ' '),
						   sp_ljust(comp->name, 16, ' '),
						   comp->registered_as));
			continue;
		}

		if (spv_has(projects, new_name))
			new_name = sp_fmt("%s-%s", base, comp->name);

		spv_set(projects, new_name, generic_spec(comp->path));
		added->push(new_name);
		lines->push(sp_fmt("  %s  %s -> corpus '%s'", sp_rjust(comp->files, 8, ' '),
					   sp_ljust(comp->name, 16, ' '), new_name));
	}

	if (!added->len) {
		lines->push("Nothing new to register.");

		return sp_join("\n", lines);
	}

	if (save_registry(projects, &error) < 0)
		return NULL;

	if (!sp_empty(error))
		return sp_strdup(error);

	lines->push(sp_fmt("Registered %zu: %s", added->len, sp_join(", ", added)));

	return sp_join("\n", lines);
}

/**
 * @brief Runs one corpus command: list, add, rm or scan.
 *
 * Registering does not move the session: index, history and memories are
 * bound at launch. A read-only registry is reported in the answer instead of
 * ending the session.
 *
 * @param args     The command words, verb first; none means "list".
 * @param current  Name of the session's own corpus, or NULL.
 * @return The text to show; NULL with a pending error on failure.
 * @exception OSError when a scanned directory cannot be listed.
 */

char *corpus_registry_handle_corpus_command(const Strv *args, const char *current)
{
	static const char *const valued[] = {
		"--min", "--kind", "--indexer", "--prompt-file", "--collection",
		"--family", "--share-family", "--exclude",
	};
	Strv *flags = Strv::create(), *rest = Strv::create();
	const char *cmd = args && args->len ? args->items[0] : "list";
	sp_val *opts = spv_dict(), *projects;
	size_t i;

	/*
	 * The valued options cannot be filtered out by their leading dash:
	 * the value would fall through to the positionals, and `scan --min
	 * 500` would read 500 as the directory to scan.
	 */

	for (i = 1; args && i < args->len; i++) {
		const char *a = args->items[i];
		char *head, *tail;
		bool sep = sp_partition(a, "=", &head, &tail);

		if (in_table(valued, SP_ARRAY_LEN(valued), head)) {
			const char *key = sp_replace(sp_lstrip_chars(head, "-"), "-", "_");

			if (sep)
				spv_set_str(opts, key, tail);
			else
				spv_set_str(opts, key, i + 1 < args->len ? args->items[++i] : "");
		} else if (sp_startswith(a, "-")) {
			flags->push(a);
		} else {
			rest->push(a);
		}
	}

	projects = corpus_registry_load_projects();

	if (!projects)
		return NULL;

	if (sp_streq(cmd, "list")) {
		Strv *names, *rows = Strv::create();

		if (!spv_len(projects))
			return sp_strdup("(no corpus registered)");

		names = spv_keys(projects)->sorted();

		for (i = 0; i < names->len; i++) {
			const char *n = names->items[i];
			const sp_val *s = spv_get(projects, n);

			rows->push(sp_fmt("  %s %s %s %s", sp_streq(n, current) ? "*" : " ",
						  sp_ljust(n, 18, ' '),
						  sp_ljust(spv_to_str(spv_get(s, "kind")), 8, ' '),
						  spv_to_str(spv_get(s, "path"))));
		}

		return sp_fmt("%s\n  (%zu corpora%s", sp_join("\n", rows), spv_len(projects),
			      current && spv_has(projects, current) ? ", * = this session)" : ")");
	}

	if (sp_streq(cmd, "add") && rest->len)
		return command_add(projects, rest, flags, opts);

	if (sp_streq(cmd, "rm") && rest->len) {
		const char *name = rest->items[0], *error;

		if (sp_streq(name, current))
			return sp_fmt("'%s' is this session's own corpus — its index, "
				      "history and memories are bound to it; relaunch "
				      "elsewhere to remove it", name);

		if (!spv_has(projects, name))
			return sp_fmt("no such corpus: %s", name);

		if (corpus_registry_machine_file()) {
			sp_val *shipped = read_registry(corpus_registry_projects_file());

			if (!shipped)
				return NULL;

			if (spv_has(shipped, name))
				return sp_fmt("'%s' is a corpus of the image: it is not removed "
					      "from here", name);
		}

		spv_pop_key(projects, name);

		if (save_registry(projects, &error) < 0)
			return NULL;

		if (!sp_empty(error))
			return sp_strdup(error);

		return sp_fmt("removed '%s' — its index is left in the store "
			      "(nothing reads it now)", name);
	}

	if (sp_streq(cmd, "scan"))
		return command_scan(projects, rest, opts);

	return sp_strdup(CORPUS_REGISTRY_CORPUS_USAGE);
}
