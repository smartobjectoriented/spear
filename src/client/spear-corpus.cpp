/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-corpus program. Corpora and their index: registry, indexing, status, MCP server, embedding. */

#include <common/sp.h>
#include <client/cli/archive_worker.h>
#include <client/cli/corpus_mcp.h>
#include <client/deploy/corpus_check.h>
#include <client/deploy/corpus_command.h>
#include <client/deploy/corpus_where.h>
#include <client/deploy/embed_worker.h>
#include <client/deploy/index_status.h>
#include <client/deploy/mount_trees.h>
#include <client/retrieval/index_corpus.h>
#include <client/retrieval/index_dir.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "check", corpus_check_main, "which corpora resolved and which are indexed, at container start" },
	{ "command", corpus_command_main, "the corpus registry: list, add, rm, scan" },
	{ "where", corpus_where_main, "the registered corpus the current directory is in" },
	{ "index", index_corpus_main, "index a build-system checkout into the vector store" },
	{ "index-dir", index_dir_main, "index any directory (ad-hoc mode)" },
	{ "status", index_status_main, "the active embedder and every collection of the index" },
	{ "mount", mount_trees_main, "the host trees a workstation container binds" },
	{ "mcp", corpus_mcp_main, "the corpus index as an MCP server on stdio" },
	{ "embed-worker", embed_worker_main, "embedding worker: texts on stdin, vectors on stdout" },
	{ "archive-worker", archive_worker_main, "history-index operations, in a process of their own" },
	{ NULL },
};

/**
 * @brief Starts spear-corpus: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
