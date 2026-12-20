/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The corpus registry (projects.json), its discovery and the /corpus commands.
 *
 * A project is a working tree with its own corpus (one collection of the
 * vector store), history and memories. What a corpus does is declared by the
 * keys of its registry entry, not inferred from its kind:
 *
 *   collection   names an existing index instead of deriving one from the path
 *   indexer      "buildsystem" (curated walk) or "generic"
 *   autoindex    build a missing index on first sight
 *   prompt_file  a domain prompt for this corpus
 *   public       the tree may be named in a public image
 *
 * Throughout this header `projects` is the registry as a dict
 * {name: spec}, and a `spec` is one entry: a dict holding at least "path" and
 * "kind". A session spec is an entry with its "name" added.
 */

#ifndef CLI_CORPUS_REGISTRY_H
#define CLI_CORPUS_REGISTRY_H

#include <common/sp.h>

/**
 * @brief Usage text of the corpus commands.
 *
 * It carries no "/corpus" prefix: the same text answers the slash command and
 * the spearka-chat corpus program.
 */

#define CORPUS_REGISTRY_CORPUS_USAGE                                        \
	"usage: list | add <name> [path] [--kind K] [--indexer I] "         \
	"[--autoindex] [--public] [--prompt-file F] | rm <name> | "         \
	"scan [path] [--min N]"

/**
 * @brief Pattern a corpus name must match in full: no slash, no space.
 */

#define CORPUS_REGISTRY_CORPUS_NAME_RE "[A-Za-z0-9][A-Za-z0-9._+-]*"

/**
 * @brief One sub-tree of a workspace that deserves a corpus of its own.
 */

struct corpus_registry_component {
	const char *name;          /**< Directory name inside the workspace. */
	const char *path;          /**< Its resolved absolute path. */
	const char *files;         /**< Indexable files, "N" or "N+" when the count stopped
				    *   early; NULL for a registered tree, which is not
				    *   counted. */
	const char *registered_as; /**< Corpus that already owns the tree, or NULL. */
};

/**
 * @brief Path of the registry file, projects.json in the configuration directory.
 *
 * @return The path currently in use.
 */

const char *corpus_registry_projects_file(void);

/**
 * @brief Points the registry at another file.
 *
 * @param path  The file read and written from now on.
 */

void corpus_registry_set_projects_file(const char *path);

/**
 * @brief Directory a relative corpus path is rooted at.
 *
 * SPEARKA_CORPUS_ROOT when set, else the repository root. It is a fixed prefix
 * for the registry, distinct from the root of the session's current corpus.
 *
 * @return The directory; "" when there is none.
 */

const char *corpus_registry_corpora_root(void);

/**
 * @brief Absolute path of a registered corpus, honouring the corpora root.
 *
 * @param path  Path as the registry spells it.
 * @return `path` itself when absolute or when there is no corpora root, else
 *         the normalised path under that root.
 */

const char *corpus_registry_resolve_corpus_path(const char *path);

/**
 * @brief The machine's registry, when a container reads it beside the image's.
 *
 * The launcher mounts the host's projects.json and names it in
 * SPEARKA_MACHINE_REGISTRY; the trees it declares are mounted at their own
 * paths, so its paths hold inside as on the host.
 *
 * @return The file's path; NULL when none is named or it is the registry itself.
 */

const char *corpus_registry_machine_file(void);

/**
 * @brief Reads the registry.
 *
 * Tolerates the legacy {name: path} form (read as a generic corpus) and keeps
 * every extra key of an entry. The shipped registry wins over the machine's
 * one (corpus_registry_machine_file()) on a name, and both over the corpus
 * declarations of the knowledge layers (rag/projects.json), which only add
 * names. A relative path of the machine's registry is rooted at
 * SPEARKA_MACHINE_CORPUS_ROOT, the host's corpora root. Reserved names and
 * unusable families are reported once on the standard error stream and
 * ignored. When SPEARKA_SOURCE_REGISTRY names
 * the registry of a mounted source checkout's host, its declared standards
 * and corpus relationships are overlaid. Every path is returned resolved.
 *
 * @return The projects, {name: spec}; an empty dict when no registry is readable.
 */

sp_val *corpus_registry_load_projects(void);

/**
 * @brief Writes the registry.
 *
 * With a machine's registry beside the image's, the names the image does not
 * declare go there and the image's file is left alone; otherwise the registry
 * file itself is written. Either is rewritten in place, never replaced, since
 * it can be a bind-mounted file. An entry the knowledge layers declare is
 * written only once changed.
 *
 * @param projects  The projects, {name: spec}.
 * @return 0, or -1 with a pending error.
 * @exception SystemExit when the file cannot be written; its message says
 *            where a corpus has to be registered instead.
 */

int corpus_registry_save_projects(const sp_val *projects);

/**
 * @brief Finds the project whose tree contains a directory.
 *
 * @param projects  The projects, {name: spec}.
 * @param cwd       Directory to locate; NULL for the current one.
 * @return The project's name, or NULL when the directory is in no project.
 *         NULL is also the failure value: test sp_err().
 * @exception KeyError when an entry has no "path".
 */

const char *corpus_registry_detect_project(const sp_val *projects, const char *cwd);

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

Map *corpus_registry_corpora_below(const sp_val *projects, const char *cwd);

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
						    int64_t min_files);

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
					      int64_t min_files);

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

sp_val *corpus_registry_umbrella_spec(const char *path, const Map *below);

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

bool corpus_registry_excludes_path(const sp_val *spec, const char *path);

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

sp_val *corpus_registry_corpus_at(const char *path, const sp_val *projects);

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

sp_val *corpus_registry_resolve_project_at_startup(void);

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

char *corpus_registry_handle_corpus_command(const Strv *args, const char *current);

#endif
