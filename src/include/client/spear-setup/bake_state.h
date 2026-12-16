/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a user's state adds to an image, written into the image itself.
 *
 * A session in a container registers trees, indexes them and records what it
 * learned, all in the user's state directory. Baked, that becomes part of a
 * new image:
 *
 *   the corpora the user registered   -> the image's registry
 *   their index                       -> the image's index
 *   the knowledge that was accepted   -> the image's common knowledge
 *   the skills that were saved        -> the image's skills
 *   the rules that were learned       -> a rule of the image, for every tree
 *
 * Run as root in a container of the image, with the state mounted; the
 * launcher then commits that container. A corpus path under the user's home
 * is rewritten relative to it, which is how an image names its trees.
 */

#ifndef SPEAR_SETUP_BAKE_STATE_H
#define SPEAR_SETUP_BAKE_STATE_H

#include <common/sp.h>

class VectorStore;

/**
 * @brief Chunks copied per round from one index to the other.
 */

#define BAKE_STATE_BATCH 500

/**
 * @brief File name of the image's rule holding the learned rules.
 */

#define BAKE_STATE_LEARNED_RULE "90-learned-shared.md"

/**
 * @brief Header of that rule: it reaches the turns a learned rule reaches.
 */

#define BAKE_STATE_LEARNED_HEADER "---\nscope: global\ntasks: implementation, mixed, general\n---\n"

/**
 * @brief Names the collection a registry entry is indexed into.
 *
 * @param ctx   The caller's context.
 * @param spec  The registry entry.
 * @return The collection name; NULL with a pending error on failure.
 */

typedef const char *(*bake_state_collection_name_fn)(void *ctx, const sp_val *spec);

/**
 * @brief Merges the user's corpora into the shipped registry.
 *
 * Each added entry is given its collection by name: derived from the path, it
 * would not survive the path being rewritten relative to the user's home.
 * Entries the shipped registry already names, and entries without "path", are
 * left out.
 *
 * @param user                 The user's registry, {name: spec}.
 * @param shipped              The shipped registry, {name: spec}.
 * @param home                 The user's home directory; NULL or "" to keep paths.
 * @param collection_name_for  Names an entry's collection.
 * @param ctx                  Context of `collection_name_for`.
 * @param added                Receives the names added, sorted. May be NULL.
 * @return The merged registry; NULL with a pending error on failure.
 */

sp_val *bake_state_bake_registry(const sp_val *user, const sp_val *shipped, const char *home,
				 bake_state_collection_name_fn collection_name_for, void *ctx,
				 Strv **added);

/**
 * @brief Copies named collections from one store into another, vectors included.
 *
 * A collection of that name in the target is replaced. A collection the
 * source does not have is left out.
 *
 * @param own      The user's store, read.
 * @param shipped  The image's store, written.
 * @param wanted   Names of the collections to copy.
 * @return A dict {collection name: number of chunks}, sorted by name; NULL
 *         with a pending error on failure.
 * @exception Exception when the target store fails.
 */

sp_val *bake_state_bake_index(VectorStore *own, VectorStore *shipped,
			      const Set *wanted);

/**
 * @brief Adds the user's active knowledge records to the common store.
 *
 * Records of ad hoc workspaces stay behind: they are named after a path of
 * one machine.
 *
 * @param source  The user's knowledge database.
 * @param target  The common knowledge database, created when missing.
 * @param schema  SQL that creates the store's tables.
 * @param active  Lifecycle value of an active record.
 * @return The number of records added, 0 when `source` does not exist; -1
 *         with a pending error on failure.
 * @exception Exception when a database cannot be opened or written.
 * @exception JSONDecodeError when a record's body is not JSON.
 */

int64_t bake_state_bake_knowledge(const char *source, const char *target, const char *schema,
				  const char *active);

/**
 * @brief Copies the user's skills over the image's.
 *
 * @param source  The user's skill directory.
 * @param target  The image's skill directory, created when missing.
 * @return The names of the skills copied, sorted, without ".md"; none when
 *         `source` is not a directory. NULL with a pending error on failure.
 * @exception OSError when a file cannot be copied.
 */

Strv *bake_state_bake_skills(const char *source, const char *target);

/**
 * @brief Adds the rules the user taught to the image's rule of learned ones.
 *
 * @param source     The user's file of learned rules, one per line.
 * @param rules_dir  The image's rule directory.
 * @return The number of rules that were new, 0 when `source` cannot be read;
 *         -1 with a pending error on failure.
 * @exception OSError when the image's rule cannot be read or written.
 */

int64_t bake_state_bake_learned_rules(const char *source, const char *rules_dir);

/**
 * @brief Entry point of the spear-setup bake-state program.
 *
 * Takes two arguments: the state directory and the home directory of the
 * user. Prints one line per kind of content baked, then opens the image's
 * index and common knowledge to every user.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status: 0, or 2 on a usage error.
 */

int bake_state_main(int argc, char **argv);

#endif
