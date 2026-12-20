/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The corpus registry from a shell: list, add, rm and scan, the same command
 * as /corpus inside a chat session and the same code.
 */

#ifndef CLI_CORPUS_COMMAND_H
#define CLI_CORPUS_COMMAND_H

#include <common/sp.h>

class CorpusCommand;

/**
 * @brief The corpus registry from a shell: list, add, rm and scan.
 */

class CorpusCommand {
public:
	/**
	 * @brief Entry point of spearka-chat corpus list, add, rm and scan.
	 *
	 * Prints the answer of the command its arguments spell, verb first; no
	 * argument lists the registry. Run outside a session, so no corpus is the
	 * current one.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector: the command words.
	 * @return 0 once the answer is printed; 1 on failure, or the status a
	 *         command ended the program with.
	 */

	static int main(int argc, char **argv);

	/**
	 * @brief Entry point of spearka-chat corpus reindex.
	 *
	 *     spearka-chat corpus reindex [NAME]...
	 *
	 * Rebuilds the index of each named corpus, every registered one when
	 * none is named, as /reindex does in a session on that corpus: same
	 * indexer, root, exclusions and collection. A corpus that fails is
	 * reported and the others still run.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector: the corpus names.
	 * @return 0 when every index was rebuilt; 1 otherwise.
	 */

	static int reindex(int argc, char **argv);
};

#endif
