/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The search index of the history archive.
 *
 * The JSONL archive remains authoritative. The operations on its search index
 * are serialised across sessions by a lock beside the store, and each opens
 * the store afresh.
 */

#ifndef CLI_HISTORY_INDEX_H
#define CLI_HISTORY_INDEX_H

#include <common/sp.h>

/**
 * @brief Name of the collection holding the history archive.
 */

#define HISTORY_INDEX_COLLECTION "edgem_archive"

/**
 * @brief Indexes one archive record for history search.
 *
 * The content is cut at 1500 characters, and a record shorter than 40 is not
 * indexed. The entry's id derives from the timestamp and the first 80
 * characters, so indexing a record again replaces it. The collection is
 * indexed with the active embedder; one indexed with another model is
 * dropped first, the JSONL archive staying authoritative.
 *
 * @param db_path  Directory of the vector store.
 * @param rec      The record: "ts", "role", "content".
 * @param project  Project the record belongs to.
 * @return 0; -1 with a pending error on failure.
 * @exception Exception when the vector store fails.
 */

int history_index_add(const char *db_path, const sp_val *rec, const char *project);

/**
 * @brief Removes the history-index entries whose text matches a pattern.
 *
 * Prunes the search index only: the append-only archive on disk is never
 * touched.
 *
 * @param db_path  Directory of the vector store.
 * @param pattern  Regular expression, matched without regard to case.
 * @return A report of what was removed, or "(history index empty)"; NULL with
 *         a pending error on failure.
 * @exception ValueError when the pattern is not a valid regular expression.
 * @exception Exception when the vector store fails.
 */

char *history_index_forget(const char *db_path, const char *pattern);

/**
 * @brief Searches the history archive.
 *
 * Over-fetches, drops the query echoing itself and duplicates, and ranks the
 * entries holding real tool output first.
 *
 * @param db_path  Directory of the vector store.
 * @param query    What to look for.
 * @param n        Entries returned at most.
 * @return The entries, each headed by its timestamp, role and project, or a
 *         one-line message when there is nothing; NULL with a pending error
 *         on failure.
 * @exception Exception when the vector store fails.
 */

char *history_index_search(const char *db_path, const char *query, int64_t n);

#endif
