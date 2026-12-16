/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Generic directory indexer, for the ad-hoc mode.
 *
 * Indexes any source tree (the current directory by default) into the
 * collection adhoc_<md5(realpath)[:8]>, unless --collection names a
 * registered one. The default follows the tag scheme of the ad-hoc history
 * and memories, so the chat picks the index up at its next launch or right
 * after /reindex.
 *
 *     spear-chat corpus index-dir [root] [--max-files N] [--exclude DIR]...
 *         [--collection NAME] [--include-build] [--allow-partial]
 *
 * --max-files is a runaway guard, not a scope tool: reaching it is an error,
 * because a truncated index answers from whichever directories came first.
 * --exclude decides what belongs in a corpus: a bare name skips every
 * directory so named, a path skips that one directory relative to the root.
 *
 * The settings derive from the program's arguments the first time one of
 * them is asked for.
 */

#ifndef RETRIEVAL_INDEX_DIR_H
#define RETRIEVAL_INDEX_DIR_H

#include <common/sp.h>

/**
 * @brief The walk reached the file cap: what was collected is an arbitrary prefix.
 *
 * Its payload is a dict whose "files" lists the [path, relative path] pairs
 * collected so far; its message is "file cap reached".
 */

SP_EXC_DECLARE(TreeTruncated);

/** @brief Name of the executable whose entry point is index_dir_main(). */

#define INDEX_DIR_PROGRAM "spear-chat corpus index-dir"

/** @brief Size above which a file is not indexed. */

#define INDEX_DIR_MAX_FILE_BYTES 200000

/**
 * @brief One file to index.
 */

struct index_dir_file {
	const char *path;    /**< Where to read it. */
	const char *relpath; /**< Its path relative to the root, as indexed. */
};

/**
 * @brief What index_dir_parse_args() read on a command line.
 */

struct index_dir_parse_args_result {
	const char *root;         /**< First argument that is not a flag; NULL when none. */
	int64_t max_files;        /**< Value of --max-files; 0 when absent. */
	Strv *excludes; /**< Values of --exclude, in order. */
	bool include_build;       /**< --include-build was given. */
	bool allow_partial;       /**< --allow-partial was given. */
	const char *collection;   /**< Value of --collection; NULL when absent. */
};

/**
 * @brief Writes the refusal printed when the file cap is reached.
 *
 * @param payload  Payload of the TreeTruncated error.
 * @return The message: the cap, what to do about it, and the eight top-level
 *         directories that filled it with their file counts.
 */

char *tree_truncated_report(const sp_val *payload);

/**
 * @brief Reads a command line.
 *
 * --help and -h print the usage and stop the program: asking for the usage
 * must not write a collection. Unknown flags are ignored.
 *
 * @param argv  Arguments, program name excluded.
 * @return What was read; NULL with a pending error on failure.
 * @exception SystemExit with status 0 after printing the usage.
 * @exception ValueError when the value of --max-files is not an integer.
 */

struct index_dir_parse_args_result *index_dir_parse_args(const Strv *argv);

/**
 * @brief Derives every setting of the indexer from arguments.
 *
 * Replaces what was derived from the program's own arguments.
 *
 * @param argv  Arguments, program name excluded.
 * @return 0; -1 with a pending error on failure.
 * @exception SystemExit as index_dir_parse_args().
 * @exception ValueError when --max-files or SPEAR_INDEX_MAX_FILES is not an
 *            integer.
 */

int index_dir_configure(const Strv *argv);

/**
 * @brief Gives the tree being indexed.
 *
 * @return The root named by the arguments, else the current directory, with
 *         its symbolic links resolved.
 */

const char *index_dir_root(void);

/**
 * @brief Gives the tag of the tree.
 *
 * @return The first eight hex digits of the MD5 of index_dir_root().
 */

const char *index_dir_tag(void);

/**
 * @brief Gives the collection the index is written to.
 *
 * @return The one named by --collection, else "adhoc_" followed by the tag.
 */

const char *index_dir_collection_name(void);

/**
 * @brief Gives the directory of the vector store.
 *
 * @return SPEAR_DB_PATH, else the store directory of the state
 *         directory (VectorStore::dir_in()).
 */

const char *index_dir_db_path(void);

/**
 * @brief Tells whether a truncated index is built on purpose.
 *
 * @return true when --allow-partial was given.
 */

bool index_dir_allow_partial(void);

/**
 * @brief Gives the file cap.
 *
 * @return The value of --max-files, else SPEAR_INDEX_MAX_FILES, else 60000.
 */

int64_t index_dir_max_files(void);

/**
 * @brief Gives the extensions indexed.
 *
 * @return The extensions, dot included.
 */

const Set *index_dir_extensions(void);

/**
 * @brief Gives the file names indexed whatever their extension.
 *
 * @return The names.
 */

const Set *index_dir_basenames(void);

/**
 * @brief Gives the directory names the walk never enters.
 *
 * The built-in names, plus the --exclude values without a separator, minus
 * "build" under --include-build.
 *
 * @return The names.
 */

const Set *index_dir_skip_dirs(void);

/**
 * @brief Gives the directory suffixes of pristine and backup snapshots, never entered.
 *
 * @return The suffixes, dot included.
 */

const Strv *index_dir_skip_dir_suffixes(void);

/**
 * @brief Gives the single directories the walk never enters.
 *
 * The --exclude values spelled with a separator, normalised, plus the
 * generated subtrees of build/ under --include-build.
 *
 * @return The paths, relative to the root.
 */

const Set *index_dir_skip_rel_paths(void);

/**
 * @brief Decides whether the walk stays out of a directory.
 *
 * @param name     Name of the directory.
 * @param relpath  Its path relative to the root.
 * @return true to skip it.
 */

bool index_dir_skip_dir(const char *name, const char *relpath);

/**
 * @brief Decides whether a file is indexed, on its name alone.
 *
 * @param name  File name.
 * @return true for a known base name, a name ending in "_defconfig" or an
 *         indexed extension.
 */

bool index_dir_wanted(const char *name);

/**
 * @brief Walks the root for the files to index.
 *
 * Files larger than INDEX_DIR_MAX_FILE_BYTES, or that cannot be examined,
 * are left out.
 *
 * @return The files (struct index_dir_file *); NULL with a pending error on
 *         failure.
 * @exception TreeTruncated when the file cap is reached and a partial index
 *            is not allowed.
 */

Vec *index_dir_collect(void);

/**
 * @brief Entry point of `spear-chat corpus index-dir`.
 *
 * Builds the index in a working collection and swaps it in at the end, so a
 * failure leaves the previous index intact.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 on success, 2 when the file cap refused the tree, 1 when
 *         indexing failed.
 */

int index_dir_main(int argc, char **argv);

#endif
