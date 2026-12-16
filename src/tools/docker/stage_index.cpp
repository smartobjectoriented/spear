/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Stages the index of the baked corpora: the collections the image registry
 * names for them, exported from the host's vector store.
 */

#include <tools/docker/stage_index.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>

#include <client/retrieval/vector_store.h>

/**
 * @brief The program's description in its help.
 */

#define DESCRIPTION                                                                     \
	"Export selected vector-store collections without copying or opening the host "  \
	"store for writing.\n\n"                                                        \
	"Only the selected collections are copied, their records and their graphs as "   \
	"they are: no embedding is recomputed. The build host must stop indexing while " \
	"exporting: the source is compared before and after the copy, and a change "     \
	"fails the export.\n"

/**
 * @brief Copies the selected collections of a store into a new one.
 *
 * @param index  Directory of the host store.
 * @param out    Directory of the staged store; must not exist.
 * @param keep   Dict mapping collection names to human-readable corpus names.
 * @return Dict {collection name: number of records} of the collections
 *         copied; NULL with a pending error, the destination then removed.
 * @exception RuntimeError when out exists, a writer is active on the source,
 *            the source changed during the copy or the staged store fails its
 *            integrity check.
 */

sp_val *stage_index_export_index(const char *index, const char *out, const sp_val *keep)
{
	return VectorStore::export_(index, out, spv_keys(keep));
}

/**
 * @brief Orders [collection, name] pairs by corpus name.
 *
 * @param a    First pair (sp_val list).
 * @param b    Second pair.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_name(const void *a, const void *b, void *ctx)
{
	return strcmp(spv_as_str(spv_at(static_cast<const sp_val*>(a), 1)), spv_as_str(spv_at(static_cast<const sp_val*>(b), 1)));
}

/**
 * @brief Program entry: stages the index of the baked corpora into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--bake a,b] [--registry FILE] [--index DIR] OUT.
 * @return 0; 1 on an error; 2 on a command-line mistake.
 */

int stage_index_main(int argc, char **argv)
{
	Args *ap = Args::create(SP_TEMP(struct sp_args_parser_opt, { .description = DESCRIPTION }));
	sp_val *args, *registry, *keep = spv_dict(), *counts, *pairs = spv_list(), *pair;
	Strv *bake, *files;
	const char *index, *out, *collection;
	int64_t size = 0;
	char *text;
	size_t i;

	ap->add("--bake", SP_TEMP(struct sp_args_opt, { .dflt = spv_str(""),
		    .help = "comma-separated corpus names" }));
	ap->add("--registry", SP_TEMP(struct sp_args_opt, {
		    .dflt = spv_str(sp_path_div(sp_app_root(), "docker/projects.docker.json",
						NULL)) }));
	ap->add("--index", SP_TEMP(struct sp_args_opt, {
		    .dflt = spv_str(VectorStore::dir_in(sp_path_div(sp_app_root(), "client", NULL))) }));
	ap->add("out", NULL);
	args = ap->parse_argv(argc, argv);
	if (!args)
		return Args::exit_code();

	index = sp_path_pure(Args::get_str(args, "index"));
	out = sp_path_pure(Args::get_str(args, "out"));

	if (!sp_fs_is_file(sp_path_div(index, VECTOR_STORE_CATALOG_FILE, NULL))) {
		if (sp_fs_mkdir(out, 0777, true, true))
			goto fail;

		printf("   index    (none at %s \xe2\x80\x94 image carries no index)\n", index);

		return 0;
	}

	text = sp_fs_read_text(Args::get_str(args, "registry"));
	if (!text)
		goto fail;

	registry = sp_json_loads(text);
	if (!registry)
		goto fail;

	bake = sp_split(Args::get_str(args, "bake"), ",");

	for (i = 0; i < bake->len; i++) {
		const char *name = bake->items[i];
		sp_val *spec, *named;

		if (sp_empty(name))
			continue;

		spec = spv_get(registry, name);
		named = spec ? spv_get(spec, "collection") : NULL;

		if (spv_truthy(named) && spv_is_str(named)) {
			spv_set_str(keep, spv_as_str(named), name);
		} else {
			fflush(stdout);
			fprintf(stderr, "   index    %s not in image registry\n", name);
		}
	}

	printf("   index    exporting %zu selected collections (no full copy/VACUUM)\n",
	       spv_len(keep));
	fflush(stdout);
	counts = stage_index_export_index(index, out, keep);
	if (!counts)
		goto fail;

	SPV_DICT_FOREACH(keep, collection, pair)
		spv_append(pairs, spv_list_of(2, spv_str(collection), pair));

	spv_sort(pairs, by_name, NULL);

	SPV_LIST_FOREACH(pairs, pair) {
		const char *coll = spv_as_str(spv_at(pair, 0));
		const char *name = spv_as_str(spv_at(pair, 1));

		if (spv_has(counts, coll)) {
			printf("   index    %s %s  (%s chunks)\n", sp_ljust(name, 16, ' '), coll,
			       spv_to_str(spv_get(counts, coll)));
			fflush(stdout);
		} else {
			fprintf(stderr, "   index    %s NO INDEX on this host\n",
				sp_ljust(name, 16, ' '));
		}
	}

	files = sp_fs_rglob(out, "*");
	if (!files)
		goto fail;

	for (i = 0; i < files->len; i++) {
		if (sp_fs_is_file(files->items[i]))
			size += sp_fs_getsize(files->items[i]);
	}

	printf("   index    %zu collections kept: %.0f MB\n", spv_len(counts),
	       (double)size / (1 << 20));

	return 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
