/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Copies selected corpus trees into the image, where the registry expects them.
 *
 * The image mounts working copies by default, and that is right for a
 * workstation: a tree baked into an image is stale the next morning. It is
 * wrong for the one case this exists for -- handing the container to someone
 * who has none of those trees. There, an empty /corpora is not a stale
 * corpus, it is no corpus, and the session answers by citing files that are
 * not there.
 *
 * So a build names what to bake. Nothing is baked by default, and a mount at
 * /corpora still shadows whatever was baked, so the workstation keeps
 * behaving exactly as it did.
 *
 *     spearka-tools stage-corpora --bake so3,so3-doc,u-boot  OUT
 *
 * Where each tree lands is not decided here: it is read from the registry
 * spearka-tools gen-registry has just written, which is the same mapping the
 * container resolves paths through. Deriving it a second time is how the two
 * would come to disagree.
 *
 * What of a tree is copied depends on what the tree is. A tree git tracks is
 * copied as git has it: the tracked files, and none of the build output, the
 * attached components or the snapshots beside them -- a checkout with its
 * build products is several times its own size. A tree git does not track is
 * a fetched component, and is copied whole but for its build output. Either
 * way the directories the registry excludes from indexing are left out of the
 * image too: they are the vendored trees that are corpora of their own, and
 * the generated ones. A corpus that lives inside another is baked at its own
 * path, so naming both bakes both, each by its own rule.
 */

#ifndef SCRIPTS_DOCKER_STAGE_CORPORA_H
#define SCRIPTS_DOCKER_STAGE_CORPORA_H

#include <common/sp.h>

class StageCorporaExcluder;

/**
 * @brief Never copied into an image: build products and history, not
 *        sources. A .git alone routinely outweighs the tree it belongs to.
 */

extern const char *const stage_corpora_prune[];

/**
 * @brief Number of entries of stage_corpora_prune.
 */

#define STAGE_CORPORA_PRUNE_LEN 5

/**
 * @brief Directories a fetched component's build leaves behind.
 *
 * A tracked tree needs none of this list: git already says.
 */

extern const char *const stage_corpora_build_dirs[];

/**
 * @brief Number of entries of stage_corpora_build_dirs.
 */

#define STAGE_CORPORA_BUILD_DIRS_LEN 3

/**
 * @brief Suffix of a `<tree>.back`: the previous attached tree, kept by a
 *        re-attach; a stale snapshot that is never a source, wherever it sits.
 */

#define STAGE_CORPORA_SNAPSHOT_SUFFIX ".back"

/**
 * @brief File suffixes of a fetched component's build output.
 */

extern const char *const stage_corpora_build_suffixes[];

/**
 * @brief Number of entries of stage_corpora_build_suffixes.
 */

#define STAGE_CORPORA_BUILD_SUFFIXES_LEN 14

/**
 * @brief What the Dockerfile copies out of the repository itself, whatever a
 *        build chose to bake.
 *
 * Kept in step with the COPY lines there by hand, because the alternative is
 * a registry that promises corpora the image deliberately does not carry --
 * llama.cpp-next is gigabytes of build artefacts, excluded on purpose, and
 * every container then opened with "missing" lines that were never going to
 * be anything else.
 */

extern const char *const stage_corpora_from_repo[];

/**
 * @brief Number of entries of stage_corpora_from_repo.
 */

#define STAGE_CORPORA_FROM_REPO_LEN 1

/**
 * @brief Reads the host registry and the image registry.
 *
 * @param layers  The knowledge layers the image is built from, lowest
 *                first, whose corpus declarations join the host registry
 *                under its own entries.
 * @param host    Receives the host registry, projects.json of the
 *                configuration directory.
 * @param image   Receives docker/projects.docker.json.
 * @return 0, or -1 with a pending error.
 * @exception OSError, JSONDecodeError when either cannot be read.
 */

int stage_corpora_registries(const Strv *layers, sp_val **host, sp_val **image);

/**
 * @brief A size for the build log, in whole megabytes.
 *
 * @param n  Bytes.
 * @return "<n> MB", rounded half to even; "0 MB" for nothing.
 */

char *stage_corpora_human(int64_t n);

/**
 * @brief The files git tracks under a directory, relative to it.
 *
 * @param src  The tree.
 * @return The files; NULL for a tree git does not track: a fetched
 *         component, or a tree outside any repository. No error is left
 *         pending.
 */

Strv *stage_corpora_tracked_files(const char *src);

/**
 * @brief The registry's exclusions, with the indexer's reading: a bare name
 *        skips every directory so named, a path skips that one directory
 *        under the root.
 */

class StageCorporaExcluder {
public:
	Set *names; /**< Bare names. */
	Set *paths; /**< Relative paths, normalised. */

	/**
	 * @brief Builds the excluder of a corpus.
	 *
	 * @param excludes  The registry's "exclude" list; NULL for none.
	 * @return The excluder.
	 */

	static StageCorporaExcluder *create(const sp_val *excludes);

	/**
	 * @brief Whether a path of the tree is excluded.
	 *
	 * @param rel   The path, relative to the tree's root.
	 * @return true when one of its components is an excluded name, or one of its
	 *         leading paths an excluded path.
	 */

	bool skips(const char *rel) const;
};

/**
 * @brief Copies the tracked files of a tree, links as links.
 *
 * Excluded paths and files inside a snapshot directory are left out.
 *
 * @param src       The tree.
 * @param dst       Where it lands.
 * @param files     Its tracked files, relative to it.
 * @param excluder  The corpus's exclusions.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when a file cannot be copied.
 */

int stage_corpora_copy_tracked(const char *src, const char *dst, const Strv *files,
			       const StageCorporaExcluder *excluder);

/**
 * @brief Copies a fetched tree whole, links as links, but for its build output.
 *
 * Left out: the pruned names, the excluded paths, build directories and
 * snapshots, files with a build suffix. Existing directories are merged.
 *
 * @param src       The tree.
 * @param dst       Where it lands.
 * @param excluder  The corpus's exclusions.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the tree cannot be listed.
 * @exception ShutilError with the entries that could not be copied.
 */

int stage_corpora_copy_fetched(const char *src, const char *dst,
			       const StageCorporaExcluder *excluder);

/**
 * @brief Copies one corpus tree.
 *
 * @param src      The tree.
 * @param dst      Where it lands, created.
 * @param spec     The corpus's host registry entry.
 * @param written  Receives the bytes the destination grew by.
 * @param how      Receives how it was copied.
 * @return 0, or -1 with a pending error.
 * @exception OSError, ShutilError as the copies raise them.
 */

int stage_corpora_copy(const char *src, const char *dst, const sp_val *spec, int64_t *written,
		       const char **how);

/**
 * @brief Disk usage of a path, as `du -sb` counts it.
 *
 * @param path  The path.
 * @return The bytes; 0 when du reports nothing.
 */

int64_t stage_corpora_size(const char *path);

/**
 * @brief Program entry: bakes the named corpora into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--bake a,b] [--restrict-registry]
 *              [--inherit-registry FILE] OUT.
 * @return 0; 1 when a named corpus is unknown or absent, or on an error; 2
 *         on a command-line mistake.
 */

int stage_corpora_main(int argc, char **argv);

#endif
