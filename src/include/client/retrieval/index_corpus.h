/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Indexes a build-system checkout into the vector store.
 *
 * Run once, or again after the tree changes, to rebuild the index. The tree
 * is the one named on the command line, else the current directory; each
 * checkout gets its own collection in the same store. The walk is curated:
 * recipes, configuration, documentation, scripts and a few source trees, cut
 * into overlapping chunks of lines.
 *
 * The tree, the store and the collection derive from the program's
 * arguments the first time one of them is asked for.
 */

#ifndef RETRIEVAL_INDEX_CORPUS_H
#define RETRIEVAL_INDEX_CORPUS_H

#include <common/sp.h>

class IndexCorpusFile;

/** @brief Name of the executable whose entry point is index_corpus_main(). */

#define INDEX_CORPUS_PROGRAM "spear-chat corpus index"

/** @brief Characters a chunk aims for, the newline of each line included. */

#define INDEX_CORPUS_CHUNK_SIZE 1500

/** @brief Characters of the end of a chunk repeated at the start of the next. */

#define INDEX_CORPUS_CHUNK_OVERLAP 200

/**
 * @brief Characters a chunk never exceeds.
 *
 * Chunks are cut on lines, and a binary or minified file has almost none.
 */

#define INDEX_CORPUS_MAX_CHUNK_CHARS (4 * INDEX_CORPUS_CHUNK_SIZE)

/** @brief Size above which a file of scripts/ is not indexed. */

#define INDEX_CORPUS_MAX_SCRIPT_BYTES 100000

/**
 * @brief One file to index.
 */

class IndexCorpusFile {
public:
	const char *path;    /**< Where to read it. */
	const char *relpath; /**< Its path relative to the checkout, as indexed. */

	/**
	 * @brief Names the kind of a file after its extension.
	 *
	 * @param filepath  File.
	 * @return The kind, "unknown" for an extension that has none.
	 */

	static const char *type(const char *filepath);
};

/**
 * @brief Gives the extensions indexed as text.
 *
 * @return The extensions, dot included.
 */

const Set *index_corpus_text_extensions(void);

/**
 * @brief Gives the directory names the walk never enters.
 *
 * @return The names.
 */

const Set *index_corpus_skip_dirs(void);

/**
 * @brief Gives the file names never indexed.
 *
 * @return The names.
 */

const Set *index_corpus_skip_names(void);

/**
 * @brief Gives the source trees whose .c and .h files are indexed too.
 *
 * @return The prefixes, relative to the checkout, each ending with "/".
 */

const Strv *index_corpus_source_dirs(void);

/**
 * @brief Gives the embedded third-party trees left out of the source trees.
 *
 * @return The prefixes, relative to the checkout.
 */

const Strv *index_corpus_source_skip(void);

/**
 * @brief Gives the directory names skipped under scripts/, besides the general ones.
 *
 * @return The names.
 */

const Set *index_corpus_scripts_skip_dirs(void);

/**
 * @brief Reads the tree and the collection out of command-line arguments.
 *
 * Unknown flags are skipped, not taken as the tree; so is the value of
 * --exclude.
 *
 * @param argv        Arguments, program name excluded.
 * @param root        Receives the first argument that is not a flag; NULL
 *                    when there is none.
 * @param collection  Receives the value of --collection; NULL when absent.
 */

void index_corpus_parse_args(const Strv *argv, const char **root,
			     const char **collection);

/**
 * @brief Derives the tree, the store and the collection from arguments.
 *
 * Replaces what was derived from the program's own arguments.
 *
 * @param argv  Arguments, program name excluded.
 */

void index_corpus_configure(const Strv *argv);

/**
 * @brief Gives the checkout being indexed.
 *
 * @return The tree named by the arguments, else the current directory, made
 *         absolute.
 */

const char *index_corpus_project_root(void);

/**
 * @brief Gives the directory of the vector store.
 *
 * @return SPEAR_DB_PATH, else the store directory of the application
 *         directory (VectorStore::dir_in()).
 */

const char *index_corpus_db_path(void);

/**
 * @brief Gives the collection the index is written to.
 *
 * @return The one named by --collection, else "adhoc_" followed by the first
 *         eight hex digits of the MD5 of the checkout's resolved path.
 */

const char *index_corpus_collection_name(void);

/**
 * @brief Tells whether a file is text of reasonable size.
 *
 * @param fpath  File.
 * @return false when the file is larger than INDEX_CORPUS_MAX_SCRIPT_BYTES,
 *         holds a NUL byte in its first 8192 bytes, or cannot be read.
 */

bool index_corpus_is_indexable_text(const char *fpath);

/**
 * @brief Decides whether the curated walk keeps a file.
 *
 * Patches are kept only under the buildroot rootfs recipes, .c and .h files
 * only in the source trees, and otherwise the files with a text extension
 * that are neither skipped by name nor below a skipped directory.
 *
 * @param filepath  File, as a path below the checkout.
 * @return true to index it.
 */

bool index_corpus_should_index(const char *filepath);

/**
 * @brief Cuts a text into chunks of whole lines that overlap.
 *
 * A chunk still larger than INDEX_CORPUS_MAX_CHUNK_CHARS, which a single
 * very long line produces, is cut every `chunk_size` characters, each piece
 * keeping the line range of the whole.
 *
 * @param text        Text to cut.
 * @param filepath    Path of the file; not used.
 * @param chunk_size  Characters per chunk (INDEX_CORPUS_CHUNK_SIZE by default).
 * @param overlap     Characters repeated (INDEX_CORPUS_CHUNK_OVERLAP by default).
 * @return A list of dicts with "text", "start_line" and "end_line", the
 *         lines counted from 1.
 */

sp_val *index_corpus_chunk_text(const char *text, const char *filepath, int64_t chunk_size,
				int64_t overlap);

/**
 * @brief Names the part of the build system a file belongs to.
 *
 * @param relpath  Path relative to the checkout.
 * @return The category, "other" when no rule matches.
 */

const char *index_corpus_classify_file(const char *relpath);

/**
 * @brief Walks the checkout for the files to index.
 *
 * In this order: build/, the source trees, home_assistant/, doc/, a few
 * files of the root, the image tree sources, then scripts/.
 *
 * @return The files (IndexCorpusFile *); NULL with a pending error
 *         on failure.
 * @exception OSError when a file of home_assistant/ cannot be examined.
 */

Vec *index_corpus_collect_files(void);

/**
 * @brief Entry point of `spear-chat corpus index`: `[checkout] [--collection NAME]`.
 *
 * Builds the index in a working collection and swaps it in at the end, so a
 * failure leaves the previous index intact. --help and -h print the usage
 * and index nothing.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 on success, 1 when indexing failed.
 */

int index_corpus_main(int argc, char **argv);

#endif
