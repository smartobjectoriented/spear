/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * History-index operations, run in a process of their own.
 *
 * The JSONL archive remains authoritative. The operations on its search index
 * are serialised across fresh workers, and a crash in the vector store cannot
 * end the interactive session.
 */

#ifndef CLI_ARCHIVE_WORKER_H
#define CLI_ARCHIVE_WORKER_H

#include <common/sp.h>

class VectorStore;

/**
 * @brief Name of the collection holding the history archive.
 */

#define ARCHIVE_WORKER_ARCHIVE_COLLECTION "edgem_archive"

/**
 * @brief Embeds one archive record for history search.
 *
 * The content is cut at 1500 characters, and a record shorter than 40 is not
 * indexed. The entry's id derives from the timestamp and the first 80
 * characters, so indexing a record again replaces it.
 *
 * @param db       The vector store.
 * @param rec      The record: "ts", "role", "content".
 * @param project  Project the record belongs to.
 * @return 0, or -1 with a pending error.
 * @exception Exception when the vector store fails.
 */

int archive_worker_archive_index(VectorStore *db, const sp_val *rec, const char *project);

/**
 * @brief Removes the archive-search entries whose text matches a pattern.
 *
 * Prunes the search index only: the append-only archive on disk is never
 * touched.
 *
 * @param db       The vector store.
 * @param pattern  Regular expression, matched without regard to case.
 * @return A report of what was removed, or "(history index empty)"; NULL with
 *         a pending error on failure.
 * @exception ValueError when the pattern is not a valid regular expression.
 * @exception Exception when the vector store fails.
 */

char *archive_worker_archive_forget(VectorStore *db, const char *pattern);

/**
 * @brief Searches the history archive.
 *
 * Over-fetches, drops the query echoing itself and duplicates, and ranks the
 * entries holding real tool output first.
 *
 * @param db     The vector store.
 * @param query  What to look for.
 * @param n      Entries returned at most (5 by default).
 * @return The entries, each headed by its timestamp, role and project, or a
 *         one-line message when there is nothing; NULL with a pending error
 *         on failure.
 * @exception Exception when the vector store fails.
 */

char *archive_worker_archive_search(VectorStore *db, const char *query, int64_t n);

/**
 * @brief Entry point of the history-index worker.
 *
 * Reads one JSON request on the standard input ("db_path", "action" and the
 * action's own keys), runs it under an exclusive lock on the store, and
 * prints {"result": text} on the standard output.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments; none is read.
 * @return The exit status: 0, or 1 when the request cannot be served.
 */

int archive_worker_main(int argc, char **argv);

#endif
