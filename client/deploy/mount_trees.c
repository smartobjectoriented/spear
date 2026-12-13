/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Lists the host trees a workstation container binds at their own paths.
 */

#include "deploy/mount_trees.h"

#include "sp_fs.h"
#include "cli/chat_settings.h"
#include "cli/corpus_registry.h"

/**
 * @brief Adds the real path of a tree to the set.
 *
 * @param seen  The set.
 * @param path  The tree, as given.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a link cannot be read.
 */

static int add_real(struct sp_set *seen, const char *path)
{
	char *real = sp_path_realpath(path);

	if (!real)
		return -1;

	sp_set_add(seen, real);

	return 0;
}

/**
 * @brief Tells whether a tree lies strictly inside another of the set.
 *
 * @param path   The tree.
 * @param trees  Every tree of the set.
 * @return true when one of them is a proper ancestor of path.
 */

static bool nested(const char *path, const struct sp_strv *trees)
{
	char *prefix;
	size_t i, len;

	for (i = 0; i < trees->len; i++) {
		if (!strcmp(path, trees->items[i]))
			continue;

		len = strlen(trees->items[i]);
		while (len && trees->items[i][len - 1] == '/')
			len--;

		prefix = sp_cat(sp_strndup(trees->items[i], len), "/", NULL);
		if (sp_startswith(path, prefix))
			return true;
	}

	return false;
}

/**
 * @brief Entry point of spear-mount-trees.
 *
 *     spear-mount-trees CWD
 *
 * Prints one directory per line, in code-point order: the real paths of the
 * corpora, of the repository and of CWD that exist, a tree lying inside
 * another being left out since binding it twice buys nothing.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0; 1 when the registry cannot be read; 2 on a usage error.
 */

int mount_trees_main(int argc, char **argv)
{
	struct sp_strv *names, *trees, *minimal = sp_strv_new();
	struct sp_set *seen = sp_set_new();
	const char *path;
	sp_val *projects;
	size_t i;

	if (argc != 2) {
		fprintf(stderr, "usage: spear-mount-trees CWD\n");

		return 2;
	}

	projects = corpus_registry_load_projects();
	if (!projects)
		goto fail;

	names = spv_keys(projects);
	for (i = 0; i < names->len; i++) {
		path = spv_get_str(spv_get(projects, names->items[i]), "path");
		if (!path) {
			sp_raise(&KeyError, "'path'");
			goto fail;
		}

		if (add_real(seen, path) < 0)
			goto fail;
	}

	if (add_real(seen, chat_settings_root_dir()) < 0 || add_real(seen, argv[1]) < 0)
		goto fail;

	trees = sp_strv_sorted(sp_set_items(seen));
	for (i = 0; i < trees->len; i++)
		if (sp_fs_is_dir(trees->items[i]) && !nested(trees->items[i], trees))
			sp_strv_push(minimal, trees->items[i]);

	printf("%s\n", sp_join("\n", minimal));

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

SP_PROGRAM("spear-mount-trees", mount_trees_main)
