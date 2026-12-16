/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Names the registered corpus the current directory is in, for the shell
 * scripts of the container image.
 */

#include <client/spear-corpus/corpus_where.h>

#include <client/cli/corpus_registry.h>

/**
 * @brief Entry point of spear-corpus where.
 *
 * Prints the corpus name, or an empty line when the directory is in none.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return 0, or 1 when the registry cannot be read.
 */

int CorpusWhere::main(int argc, char **argv)
{
	const char *name;
	sp_val *projects;

	if (sp_app_help(argc, argv,
			"\n"
			"Prints the registered corpus the current directory is in, or an\n"
			"empty line when it is in none."))
		return 0;

	projects = corpus_registry_load_projects();
	if (!projects)
		goto fail;

	name = corpus_registry_detect_project(projects, NULL);
	if (sp_err())
		goto fail;

	printf("%s\n", name ? name : "");

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

