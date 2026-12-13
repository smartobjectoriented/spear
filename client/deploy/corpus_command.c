/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The corpus registry from a shell: list, add, rm and scan.
 */

#include "deploy/corpus_command.h"

#include "cli/corpus_registry.h"

/**
 * @brief Entry point of spear-corpus-command.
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

int corpus_command_main(int argc, char **argv)
{
	struct sp_strv *words = sp_strv_from_argv(argc - 1, argv + 1);
	sp_val *status;
	char *answer;

	answer = corpus_registry_handle_corpus_command(words, NULL);
	if (answer) {
		printf("%s\n", answer);

		return 0;
	}

	/* A refused registration ends the program with the status it carries. */

	if (sp_err_is(&SystemExit)) {
		status = sp_err_payload();
		if (!sp_empty(sp_err_msg()))
			fprintf(stderr, "%s\n", sp_err_msg());

		return spv_is_number(status) ? (int)spv_as_int(status, 1) : 1;
	}

	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

SP_PROGRAM("spear-corpus-command", corpus_command_main)
