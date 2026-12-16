/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
	{ "check", CorpusCheck::main, "which corpora resolved and which are indexed, at container start" },
	{ "list", CorpusCommand::main, "the registered corpora", true },
	{ "add", CorpusCommand::main, "register a corpus: add NAME PATH", true },
	{ "rm", CorpusCommand::main, "unregister a corpus", true },
	{ "scan", CorpusCommand::main, "register the build-system checkouts found under a directory", true },
	{ "where", CorpusWhere::main, "the registered corpus the current directory is in" },
	{ "reindex", CorpusCommand::reindex, "rebuild registered corpora's indexes, as /reindex does" },
	{ "index", index_corpus_main, "index a build-system checkout into the vector store" },
	{ "index-dir", index_dir_main, "index any directory (ad-hoc mode)" },
	{ "status", IndexStatus::main, "the active embedder and every collection of the index" },
	{ "mount", MountTrees::main, "the host trees a workstation container binds" },
	{ "mcp", corpus_mcp_main, "the corpus index as an MCP server on stdio" },
	{ "embed-worker", EmbedWorker::main, "embedding worker: texts on stdin, vectors on stdout" },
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
