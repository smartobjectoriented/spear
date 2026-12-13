/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Reports, when a container starts, which corpora resolved and which of them
 * have a collection in the index.
 */

#include <client/deploy/corpus_check.h>

#include <common/sp_fs.h>
#include <common/sp_text.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/corpus_search.h>
#include <client/retrieval/vector_store.h>

/**
 * @brief Names of the corpora the image's own registry file declares.
 *
 * @return The names; an empty set when the file cannot be read or parsed.
 */

static struct sp_set *shipped_names(void)
{
	struct sp_set *names = sp_set_new();
	struct sp_strv *keys;
	sp_val *data;
	char *text;
	size_t i;

	text = sp_fs_read_text(corpus_registry_projects_file());
	if (!text) {
		if (sp_err_is(&OSError))
			sp_err_clear();

		return names;
	}

	data = sp_json_loads(text);
	if (sp_err()) {
		if (sp_err_is(&ValueError))
			sp_err_clear();

		return names;
	}

	keys = spv_keys(data);
	for (i = 0; keys && i < keys->len; i++)
		sp_set_add(names, keys->items[i]);

	return names;
}

/**
 * @brief Prints a list of names wrapped at 72 columns, each line indented.
 *
 * @param names  The names, already in order.
 * @return 0, or -1 with a pending error.
 */

static int print_wrapped(const struct sp_strv *names)
{
	struct sp_strv *lines;
	size_t i;

	lines = sp_text_wrap_width(sp_join(", ", names), 72);
	if (!lines)
		return -1;

	for (i = 0; i < lines->len; i++)
		printf("    %s\n", lines->items[i]);

	return 0;
}

/**
 * @brief Reports the corpora of the registry whose tree is missing.
 *
 * @param projects  The registry, {name: spec}.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when an entry has no "path".
 */

static int report_trees(const sp_val *projects)
{
	struct sp_strv *names = spv_keys(projects);
	int64_t found = 0, miss = 0;
	const char *root, *path;
	size_t i;

	sp_strv_sort(names);
	for (i = 0; i < names->len; i++) {
		path = spv_get_str(spv_get(projects, names->items[i]), "path");
		if (!path) {
			sp_raise(&KeyError, "'path'");

			return -1;
		}

		if (sp_fs_is_dir(path)) {
			found++;
		} else {
			miss++;
			printf("  missing: %s %s\n", sp_ljust(names->items[i], 16, ' '), path);
		}
	}

	root = corpus_registry_corpora_root();
	printf("corpora: %lld present, %lld missing (root %s)\n", (long long)found,
	       (long long)miss, sp_empty(root) ? "/" : root);

	return 0;
}

/**
 * @brief Reports the corpora present on disk that have no collection in the index.
 *
 * @param projects  The registry, {name: spec}.
 * @return 0, or -1 with a pending error.
 * @exception Exception when the index cannot be opened or listed.
 */

static int report_index(const sp_val *projects)
{
	struct sp_strv *faulty = sp_strv_new(), *unindexed = sp_strv_new();
	struct sp_strv *names = spv_keys(projects);
	struct sp_set *have = sp_set_new(), *shipped;
	struct layered_index *db;
	struct sp_vec *collections;
	const char *collection, *path;
	const sp_val *spec;
	size_t i;

	db = corpus_search_db();
	if (!db)
		return -1;

	collections = layered_index_list_collections(db);
	if (!collections)
		return -1;

	for (i = 0; i < collections->len; i++)
		sp_set_add(have, vector_collection_name(static_cast<const struct vector_collection*>(collections->items[i])));

	shipped = shipped_names();
	sp_strv_sort(names);
	for (i = 0; i < names->len; i++) {
		spec = spv_get(projects, names->items[i]);
		path = spv_get_str(spec, "path");
		if (!path || !sp_fs_is_dir(path))
			continue;

		collection = corpus_search_collection_name_for(spec);
		if (!collection)
			return -1;

		if (sp_set_has(have, collection))
			continue;

		sp_strv_push(sp_set_has(shipped, names->items[i]) ? faulty : unindexed,
			     names->items[i]);
	}

	/*
	 * Every name, not the first few: the line is there to say which corpora
	 * will answer without retrieval.
	 */

	if (faulty->len) {
		printf("  WARNING: %zu corpora of this image have no collection in its index:\n",
		       faulty->len);
		if (print_wrapped(faulty) < 0)
			return -1;

		printf("  They will answer without retrieval. Re-index on the host and "
		       "rebuild the image.\n");
	} else {
		printf("index: every corpus of the image has its collection (%zu total)\n",
		       sp_set_len(have));
	}

	if (unindexed->len) {
		printf("  %zu of your own corpora are not indexed yet:\n", unindexed->len);
		if (print_wrapped(unindexed) < 0)
			return -1;

		printf("  To index one: cd into its tree, spear-chat, then /reindex.\n");
	}

	return 0;
}

/**
 * @brief Entry point of spear-corpus check.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return 0 once the report is printed, 1 when the registry or the index
 *         cannot be read.
 */

int corpus_check_main(int argc, char **argv)
{
	sp_val *projects;

	projects = corpus_registry_load_projects();
	if (!projects || report_trees(projects) < 0)
		goto fail;

	if (report_index(corpus_registry_load_projects()) < 0)
		goto fail;

	return 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

