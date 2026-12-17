/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The knowledge layers: what people write and commit for the harness to use
 * at request time, in one layout, client/knowledge/, found in three places.
 *
 *   harness  <install>/client/knowledge (an image's holds base and project)
 *   base     <dir>/spear-private/client/knowledge, assembled into an image
 *   project  <project root>/spear-private/client/knowledge
 *
 * Each holds rules.d/ (and rules.d/corpora/), skills/, benches/, rag/ and
 * index/. Layers add up; a file of the same relative name in a higher layer
 * replaces the lower one.
 */

#ifndef CLI_KNOWLEDGE_LAYERS_H
#define CLI_KNOWLEDGE_LAYERS_H

#include <common/sp.h>

/** @brief The directory a project or a base keeps its own material in. */

#define KNOWLEDGE_LAYERS_PRIVATE "spear-private"

/** @brief The knowledge directory, relative to a checkout or to spear-private. */

#define KNOWLEDGE_LAYERS_DIR "client/knowledge"

/** @brief The sub-directories of a knowledge layer. */

#define KNOWLEDGE_LAYERS_RULES "rules.d"
#define KNOWLEDGE_LAYERS_CORPUS_RULES "rules.d/corpora"
#define KNOWLEDGE_LAYERS_SKILLS "skills"
#define KNOWLEDGE_LAYERS_BENCHES "benches"
#define KNOWLEDGE_LAYERS_RAG "rag"
#define KNOWLEDGE_LAYERS_INDEX "index"

/**
 * @brief Gives the harness layer: the knowledge directory of this install.
 *
 * @return "<application directory>/knowledge".
 */

const char *knowledge_layers_harness(void);

/**
 * @brief Finds the nearest project layer above a directory.
 *
 * @param start  The directory the search starts from, itself included.
 * @return "<dir>/spear-private/client/knowledge" for the nearest such
 *         directory at or above start; NULL when there is none.
 */

char *knowledge_layers_find_project(const char *start);

/**
 * @brief Gives the layers seen from some directories, lowest first.
 *
 * @param harness  The harness layer.
 * @param starts   Directories searched in turn for a project layer; the
 *                 first that finds one wins. NULL for none.
 * @return The harness layer, then the project layer when there is one that
 *         is not the harness layer itself.
 */

Strv *knowledge_layers_roots_from(const char *harness, const Strv *starts);

/**
 * @brief Gives the session's layers, lowest first.
 *
 * The project layer is searched from the session's directory, then from its
 * corpus root, then from the current directory. A test program gets the
 * harness layer alone: the trees above a checkout are no test's input.
 *
 * @return As knowledge_layers_roots_from().
 */

Strv *knowledge_layers_roots(void);

/**
 * @brief Gives the session's project layer.
 *
 * @return Its path; NULL when the session has none.
 */

const char *knowledge_layers_project(void);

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

Strv *knowledge_layers_files(const Strv *roots, const char *sub, const char *suffix);

/**
 * @brief Finds one file across layers.
 *
 * @param roots    The layers, lowest first.
 * @param relpath  Its path relative to a layer.
 * @return The highest layer's file; NULL when no layer has it.
 */

char *knowledge_layers_find(const Strv *roots, const char *relpath);

/**
 * @brief Gives the directory a layer's relative corpus paths are resolved against.
 *
 * @param root  The layer.
 * @return The directory holding the tree the layer belongs to: the one
 *         holding spear-private for a base or a project, the one holding
 *         the checkout for the harness.
 */

char *knowledge_layers_registry_base(const char *root);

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

sp_val *knowledge_layers_registry(const Strv *roots);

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

Strv *knowledge_layers_add_declared(sp_val *registry, const Strv *roots);

/**
 * @brief Names the removed variables this environment still sets.
 *
 * @return The names, in a fixed order; empty when none is set.
 */

Strv *knowledge_layers_removed_set(void);

/**
 * @brief Says once, on the standard error stream, that a removed variable is ignored.
 *
 * Nothing is printed when none is set.
 */

void knowledge_layers_notice_removed(void);

#endif
