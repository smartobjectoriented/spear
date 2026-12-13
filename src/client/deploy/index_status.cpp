/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Summarises the corpus index of an installation.
 */

#include <client/deploy/index_status.h>

#include <client/retrieval/embedding.h>
#include <client/retrieval/vector_store.h>

/**
 * @brief Orders two collections by name.
 *
 * @param a    First collection (struct vector_collection *).
 * @param b    Second collection.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a's name sorts before, with or after b's.
 */

static int by_name(const void *a, const void *b, void *ctx)
{
	return strcmp(vector_collection_name(static_cast<const struct vector_collection*>(a)), vector_collection_name(static_cast<const struct vector_collection*>(b)));
}

/**
 * @brief Entry point of spear-corpus status.
 *
 *     spear-corpus status [STORE]
 *
 * STORE defaults to the vector-store directory of the application. The store is only
 * read; benchmark collections (bench_*) are left out.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 once the summary is printed, 1 when there is no store or it
 *         cannot be read.
 */

int index_status_main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : vector_store_dir_in(sp_app_dir());
	struct vector_collection *collection;
	struct sp_vec *all, *kept;
	struct vector_store *store;
	const char *model;
	int64_t count;
	size_t i;

	printf("  active embedder: %s\n", embedding_active_model());
	store = vector_store_open_readonly(path);
	if (!store)
		goto fail;

	all = vector_store_list_collections(store);
	if (!all)
		goto fail;

	kept = sp_vec_new();
	for (i = 0; i < all->len; i++)
		if (!sp_startswith(vector_collection_name(static_cast<const struct vector_collection*>(all->items[i])), "bench_"))
			sp_vec_push(kept, all->items[i]);

	printf("  collections    : %zu\n", kept->len);
	sp_vec_sort(kept, by_name, NULL);
	for (i = 0; i < kept->len; i++) {
		collection = static_cast<struct vector_collection*>(kept->items[i]);
		count = vector_collection_count(collection);
		if (count < 0)
			goto fail;

		model = spv_get_str(vector_collection_metadata(collection), EMBEDDING_MODEL_KEY);
		printf("    %s%s  %s\n", sp_ljust(vector_collection_name(collection), 24, ' '),
		       sp_rjust(sp_fmt("%lld", (long long)count), 7, ' '), model ? model : "MiniLM");
	}

	return 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

