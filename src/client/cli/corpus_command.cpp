/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The corpus registry from a shell: list, add, rm and scan.
 */

#include <client/cli/corpus_command.h>

#include <client/cli/corpus_registry.h>
#include <client/cli/corpus_search.h>
#include <client/cli/session_workspace.h>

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

int CorpusCommand::main(int argc, char **argv)
{
	Strv *words = Strv::from_argv(argc - 1, argv + 1);
	sp_val *status;
	char *answer;

	if (sp_app_help(argc, argv,
			"list | add NAME [PATH] [OPTION...] | rm NAME | scan [DIR] [--min N]\n"
			"\n"
			"Lists, registers or unregisters corpora. add takes --kind, --indexer,\n"
			"--prompt-file, --collection, --family, --share-family and --exclude."))
		return 0;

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


/**
 * @brief Entry point of spearka-chat corpus reindex.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector: the corpus names.
 * @return 0 when every index was rebuilt; 1 otherwise.
 */

int CorpusCommand::reindex(int argc, char **argv)
{
	Strv *names, *failed = Strv::create();
	sp_val *projects, *spec;
	size_t i;

	if (sp_app_help(argc, argv,
			"[NAME...]\n"
			"\n"
			"Rebuilds the index of the named registered corpora, of all of them\n"
			"when none is named."))
		return 0;

	projects = session_workspace_init() < 0 ? NULL : corpus_registry_load_projects();
	if (!projects) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	names = argc > 1 ? Strv::from_argv(argc - 1, argv + 1) : spv_keys(projects);
	names->sort();

	for (i = 0; i < names->len; i++) {
		const char *name = names->items[i];

		printf("== [%zu/%zu] %s\n", i + 1, names->len, name);
		fflush(stdout);

		if (!spv_has(projects, name)) {
			fprintf(stderr, "no registered corpus %s\n", name);
			failed->push(name);
			continue;
		}

		/* Bound as a session on it is, so the indexing is /reindex's own. */

		spec = spv_dict_of("name", spv_str(name), NULL);
		spv_update(spec, spv_get(projects, name));

		if (session_workspace_set_project(spec) < 0) {
			fprintf(stderr, "%s\n", sp_err_format());
			sp_err_clear();
			failed->push(name);
		} else if (corpus_search_reindex() != 0) {
			failed->push(name);
		}
	}

	if (failed->len) {
		fprintf(stderr, "failed: %s\n", sp_join(", ", failed));

		return 1;
	}

	return 0;
}
