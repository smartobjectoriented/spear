/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Reports, when a container starts, which corpora resolved and which of them
 * have a collection in the index.
 */

#include <client/cli/corpus_check.h>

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

static Set *shipped_names(void)
{
	Set *names = Set::create();
	Strv *keys;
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
		Set::add(names, keys->items[i]);

	return names;
}

/**
 * @brief Prints a list of names wrapped at 72 columns, each line indented.
 *
 * @param names  The names, already in order.
 * @return 0, or -1 with a pending error.
 */

static int print_wrapped(const Strv *names)
{
	struct sp_text_wrap_opts opts = SP_TEXT_WRAP_DEFAULTS;
	Strv *lines;
	size_t i;

	/* A corpus name is one word: never cut at its hyphens. */

	opts.width = 72;
	opts.break_on_hyphens = false;
	opts.break_long_words = false;
	lines = sp_text_wrap(sp_join(", ", names), &opts);
	if (!lines)
		return -1;

	for (i = 0; i < lines->len; i++)
		printf("    %s\n", lines->items[i]);

	return 0;
}

/**
 * @brief Reports the corpora of the registry whose tree is missing.
 *
 * A corpus of the image whose tree is absent is named: the image is wrong. One
 * of the session's own whose tree is absent was registered where that tree
 * was mounted, so it is only counted: this container does not mount it.
 *
 * @param projects  The registry, {name: spec}.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when an entry has no "path".
 */

static int report_trees(const sp_val *projects)
{
	Strv *names = spv_keys(projects);
	Strv *unmounted = Strv::create();
	Set *shipped = shipped_names();
	int64_t found = 0, miss = 0;
	const char *root, *path;
	size_t i;

	names->sort();
	for (i = 0; i < names->len; i++) {
		path = spv_get_str(spv_get(projects, names->items[i]), "path");
		if (!path) {
			sp_raise(&KeyError, "'path'");

			return -1;
		}

		if (sp_fs_is_dir(path)) {
			found++;
		} else if (!Set::has(shipped, names->items[i])) {
			unmounted->push(names->items[i]);
		} else {
			miss++;
			printf("  missing: %s %s\n", sp_ljust(names->items[i], 16, ' '), path);
		}
	}

	root = corpus_registry_corpora_root();
	printf("corpora: %lld present, %lld missing (root %s)\n", (long long)found,
	       (long long)miss, sp_empty(root) ? "/" : root);

	if (unmounted->len) {
		printf("  %zu of your own corpora are not mounted in this container:\n",
		       unmounted->len);
		if (print_wrapped(unmounted) < 0)
			return -1;
	}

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
	Strv *faulty = Strv::create(), *unindexed = Strv::create();
	Strv *names = spv_keys(projects);
	Set *have = Set::create(), *shipped;
	LayeredIndex *db;
	Vec *collections;
	const char *collection, *path;
	const sp_val *spec;
	size_t i;

	db = corpus_search_db();
	if (!db)
		return -1;

	collections = db->list_collections();
	if (!collections)
		return -1;

	for (i = 0; i < collections->len; i++)
		Set::add(have, (static_cast<const VectorCollection*>(collections->items[i]))->get_name());

	shipped = shipped_names();
	names->sort();
	for (i = 0; i < names->len; i++) {
		spec = spv_get(projects, names->items[i]);
		path = spv_get_str(spec, "path");
		if (!path || !sp_fs_is_dir(path))
			continue;

		collection = corpus_search_collection_name_for(spec);
		if (!collection)
			return -1;

		if (Set::has(have, collection))
			continue;

		(Set::has(shipped, names->items[i]) ? faulty : unindexed)->push(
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
		       Set::len(have));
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
 * @brief Entry point of spear-chat corpus check.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return 0 once the report is printed, 1 when the registry or the index
 *         cannot be read.
 */

int CorpusCheck::main(int argc, char **argv)
{
	sp_val *projects;

	if (sp_app_help(argc, argv,
			"\n"
			"Reports which registered corpora are present under the corpus root\n"
			"and which are indexed, at container start."))
		return 0;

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

