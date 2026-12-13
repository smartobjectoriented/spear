/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The corpus registry from a shell: list, add, rm and scan, the same command
 * as /corpus inside a chat session and the same code.
 */

#ifndef DEPLOY_CORPUS_COMMAND_H
#define DEPLOY_CORPUS_COMMAND_H

#include <common/sp.h>

class CorpusCommand;

/**
 * @brief The corpus registry from a shell: list, add, rm and scan.
 */

class CorpusCommand {
public:
	/**
	 * @brief Entry point of spear-corpus list, add, rm and scan.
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
};

#endif
