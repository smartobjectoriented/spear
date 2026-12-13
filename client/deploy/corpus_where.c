/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Names the registered corpus the current directory is in, for the shell
 * scripts of the container image.
 */

#include "deploy/corpus_where.h"

#include "cli/corpus_registry.h"

int corpus_where_main(int argc, char **argv)
{
	const char *name;
	sp_val *projects;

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

SP_PROGRAM("spear-corpus-where", corpus_where_main)
