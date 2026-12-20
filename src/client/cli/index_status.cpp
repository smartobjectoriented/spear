/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Summarises the corpus index of an installation.
 */

#include <client/cli/index_status.h>

#include <client/cli/chat_settings.h>
#include <client/retrieval/embedding.h>
#include <client/retrieval/vector_store.h>

/**
 * @brief Orders two collections by name.
 *
 * @param a    First collection (VectorCollection *).
 * @param b    Second collection.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a's name sorts before, with or after b's.
 */

static int by_name(const void *a, const void *b, void *ctx)
{
	return strcmp((static_cast<const VectorCollection*>(a))->get_name(), (static_cast<const VectorCollection*>(b))->get_name());
}

/**
 * @brief Entry point of spearka-chat corpus status.
 *
 *     spearka-chat corpus status [STORE]
 *
 * STORE defaults to the store the chat uses: SPEARKA_DB_PATH, else the
 * vector-store directory of the state directory. The store is only read;
 * benchmark collections (bench_*) are left out.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 once the summary is printed, 1 when there is no store or it
 *         cannot be read.
 */

int IndexStatus::main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : chat_settings_db_path();
	VectorCollection *collection;
	Vec *all, *kept;
	VectorStore *store;
	const char *note;
	int64_t count;
	size_t i;

	if (sp_app_help(argc, argv,
			"[STORE]\n"
			"\n"
			"Prints the active embedder and every collection of the vector store,\n"
			"by default the one the chat uses."))
		return 0;

	printf("  active embedder: %s\n", embedding_active_model());
	store = VectorStore::open_readonly(path);
	if (!store)
		goto fail;

	all = VectorStore::list_collections(store);
	if (!all)
		goto fail;

	kept = Vec::create();
	for (i = 0; i < all->len; i++)
		if (!sp_startswith((static_cast<const VectorCollection*>(all->items[i]))->get_name(), "bench_"))
			kept->push(all->items[i]);

	printf("  collections    : %zu\n", kept->len);
	kept->sort(by_name, NULL);
	for (i = 0; i < kept->len; i++) {
		collection = static_cast<VectorCollection*>(kept->items[i]);
		count = VectorCollection::count(collection);
		if (count < 0)
			goto fail;

		note = embedding_unserved_note(collection);
		printf("    %s%s  %s\n", sp_ljust(collection->get_name(), 24, ' '),
		       sp_rjust(sp_fmt("%lld", (long long)count), 7, ' '),
		       note ? note : embedding_collection_model(collection));
	}

	return 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

