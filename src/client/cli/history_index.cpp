/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The search index of the history archive.
 *
 * The JSONL archive remains authoritative. The operations on its search index
 * are serialised across sessions by a lock beside the store, and each opens
 * the store afresh.
 */

#include <client/cli/history_index.h>

#include <client/retrieval/embedding.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

/**
 * @brief The arguments of one history-index operation.
 */

struct history_op {
	const sp_val *rec;   /**< add: the record, "ts", "role", "content". */
	const char *text;    /**< add: the project; forget: the pattern; search: the query. */
	int64_t n;           /**< search: entries returned at most. */
};

/**
 * @brief Tells whether the store holds the history collection.
 *
 * @param db     The vector store.
 * @param found  Receives the answer.
 * @return 0; -1 with a pending error when the collections cannot be listed.
 */

static int has_archive(VectorStore *db, bool *found)
{
	Vec *colls = VectorStore::list_collections(db);
	size_t i;

	if (!colls)
		return -1;

	*found = false;
	for (i = 0; i < colls->len; i++)
		if (sp_streq((static_cast<const VectorCollection*>(colls->items[i]))->get_name(),
			     HISTORY_INDEX_COLLECTION))
			*found = true;

	return 0;
}

/**
 * @brief Opens the history collection, indexed with the active embedder.
 *
 * A collection indexed with another model is dropped: it is only a search
 * index, and the JSONL archive stays authoritative.
 *
 * @param db      The vector store.
 * @param create  Whether to create the collection when there is none.
 * @return The collection; NULL without a pending error when there is none
 *         and @p create is false, NULL with a pending error on failure.
 * @exception Exception when the vector store fails.
 */

static VectorCollection *archive(VectorStore *db, bool create)
{
	const char *model = embedding_active_model();
	VectorCollection *coll;
	bool found;

	if (has_archive(db, &found) < 0)
		return NULL;

	if (found) {
		coll = VectorStore::get_collection(db, HISTORY_INDEX_COLLECTION);
		if (!coll)
			return NULL;

		if (sp_streq(embedding_collection_model(coll), model))
			return coll;

		if (VectorStore::delete_collection(db, HISTORY_INDEX_COLLECTION) < 0)
			return NULL;
	}

	return create ? embedding_create_collection(db, HISTORY_INDEX_COLLECTION, model) : NULL;
}

/**
 * @brief Embeds one archive record for history search.
 *
 * The content is cut at 1500 characters, and a record shorter than 40 is not
 * indexed. The entry's id derives from the timestamp and the first 80
 * characters, so indexing a record again replaces it. The vector is computed
 * on the local endpoint, never offloaded: one record per turn.
 *
 * @param db  The vector store.
 * @param op  The record and the project it belongs to.
 * @return "", or NULL with a pending error.
 * @exception Exception when the vector store fails.
 */

static char *add(VectorStore *db, const struct history_op *op)
{
	const sp_val *rec = op->rec;
	const char *content = sp_cpslice(spv_str_or(spv_get(rec, "content"), ""), 0, 1500);
	VectorCollection *coll;
	VectorStoreVectors *vec;
	sp_val *ts, *meta, *semantics;
	char *rid;

	if (sp_cplen(content) < 40)
		return (char*)"";

	coll = archive(db, true);
	if (!coll)
		return NULL;

	semantics = embedding_document_semantics(embedding_collection_model(coll), 1);
	vec = semantics ? embedding_endpoint_embed(Strv::of(content, NULL), semantics, false) : NULL;
	if (!vec)
		return NULL;

	ts = spv_has(rec, "ts") ? spv_get(rec, "ts") : spv_str("");
	rid = sp_slice(sp_md5_hex(sp_cat(spv_str_or(ts, ""), sp_cpslice(content, 0, 80), NULL)), 0,
		       16);
	meta = spv_dict_of("ts", ts,
			   "role", spv_has(rec, "role") ? spv_get(rec, "role") : spv_str(""),
			   "project", spv_str(op->text), NULL);

	if (coll->upsert(Strv::of(rid, NULL), Strv::of(content, NULL), spv_list_of(1, meta),
			 vec->data, vec->dim) < 0)
		return NULL;

	return (char*)"";
}

/**
 * @brief Removes the archive-search entries whose text matches a pattern.
 *
 * Prunes the search index only: the append-only archive on disk is never
 * touched.
 *
 * @param db  The vector store.
 * @param op  The pattern, a regular expression matched without regard to case.
 * @return A report of what was removed, or "(history index empty)"; NULL with
 *         a pending error on failure.
 * @exception ValueError when the pattern is not a valid regular expression.
 * @exception Exception when the vector store fails.
 */

static char *forget(VectorStore *db, const struct history_op *op)
{
	struct vector_store_get_opts opts = { .include = VECTOR_STORE_INCLUDE_DOCUMENTS };
	VectorCollection *coll;
	Strv *ids, *docs, *victims;
	Re *rx;
	sp_val *got;
	int64_t count;
	size_t i;

	coll = archive(db, false);
	if (!coll)
		return sp_err() ? NULL : sp_strdup("(history index empty)");

	got = VectorCollection::get(coll, &opts);
	if (!got)
		return NULL;

	rx = Re::compile(op->text, SP_RE_I);
	if (!rx)
		return NULL;

	ids = VectorStore::result_strings(spv_get(got, "ids"));
	docs = VectorStore::result_strings(spv_get(got, "documents"));
	victims = Strv::create();
	for (i = 0; i < ids->len && i < docs->len; i++) {
		Match *m = rx->search(sp_or(docs->items[i], ""));

		if (m)
			victims->push(ids->items[i]);
	}

	if (victims->len && VectorCollection::delete_(coll, victims, NULL, NULL) < 0)
		return NULL;

	count = VectorCollection::count(coll);
	if (count < 0)
		return NULL;

	return sp_fmt("removed %zu entries (index now %lld)", victims->len, (long long)count);
}

/**
 * @brief One candidate of a history search.
 */

struct hit {
	int rank;          /**< 0 for real tool output, 1 for prose. */
	double dist;       /**< Distance to the query. */
	const char *doc;   /**< The entry's text. */
	const sp_val *meta; /**< Its metadata. */
};

/**
 * @brief Orders candidates by rank, then by distance.
 *
 * @param a    First struct hit.
 * @param b    Second struct hit.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a sorts before, with or after b.
 */

static int hit_cmp(const void *a, const void *b, void *ctx)
{
	const struct hit *x = static_cast<const struct hit*>(a), *y = static_cast<const struct hit*>(b);

	if (x->rank != y->rank)
		return x->rank < y->rank ? -1 : 1;
	if (x->dist != y->dist)
		return x->dist < y->dist ? -1 : 1;

	return 0;
}

/**
 * @brief Reads a metadata key as text, with a default.
 *
 * @param meta  Metadata dict.
 * @param key   Key.
 * @param dflt  Text when the key is absent.
 * @return The value's text form.
 */

static const char *meta_text(const sp_val *meta, const char *key, const char *dflt)
{
	if (!spv_has(meta, key))
		return dflt;

	return spv_to_str(spv_get(meta, key));
}

/**
 * @brief Searches the history archive.
 *
 * Over-fetches, drops the query echoing itself and duplicates, and ranks the
 * entries holding real tool output first.
 *
 * @param db  The vector store.
 * @param op  The query and the number of entries returned at most.
 * @return The entries, each headed by its timestamp, role and project, or a
 *         one-line message when there is nothing; NULL with a pending error
 *         on failure.
 * @exception Exception when the vector store fails.
 */

static char *search(VectorStore *db, const struct history_op *op)
{
	int64_t n = op->n;
	struct vector_store_query_opts opts = { 0 };
	VectorCollection *coll;
	Set *seen;
	Vec *hits;
	Strv *out;
	sp_val *r, *docs, *metas, *dists;
	float *qvec;
	size_t dim = 0, i;
	int64_t count;

	coll = archive(db, false);
	if (!coll)
		return sp_err() ? NULL : sp_strdup("(history index empty)");

	count = VectorCollection::count(coll);
	if (count < 0)
		return NULL;

	if (count == 0)
		return sp_strdup("(history index empty)");

	/*
	 * Over-fetch, then filter: drop self-echoes (the query itself, just
	 * indexed), dedupe, and rank entries holding real tool output first.
	 * The archive also contains past hallucinated answers, and grounded
	 * excerpts are the antidote, not more model prose.
	 */

	qvec = embedding_embed_query(op->text, embedding_collection_model(coll), &dim);
	if (!qvec)
		return NULL;

	opts.query_embeddings = qvec;
	opts.n_queries = 1;
	opts.dim = dim;
	opts.n_results = 4 * n < count ? 4 * n : count;
	opts.include = VECTOR_STORE_INCLUDE_DOCUMENTS | VECTOR_STORE_INCLUDE_METADATAS |
		       VECTOR_STORE_INCLUDE_DISTANCES;
	r = VectorCollection::query(coll, &opts);
	if (!r)
		return NULL;

	docs = spv_at(spv_get(r, "documents"), 0);
	metas = spv_at(spv_get(r, "metadatas"), 0);
	dists = spv_at(spv_get(r, "distances"), 0);
	seen = Set::create();
	hits = Vec::create();
	for (i = 0; i < spv_len(docs) && i < spv_len(metas) && i < spv_len(dists); i++) {
		const char *doc = spv_str_or(spv_at(docs, i), "");
		double dist = spv_as_float(spv_at(dists, i), 0.0);
		const char *key;
		struct hit *h;

		/* The query echoing itself. */

		if (dist < 0.05)
			continue;

		key = sp_cpslice(doc, 0, 120);
		if (Set::has(seen, key))
			continue;

		Set::add(seen, key);
		h = SP_NEW(struct hit);
		h->rank = sp_contains(doc, "[tool]") || sp_contains(doc, "$ ") ? 0 : 1;
		h->dist = dist;
		h->doc = doc;
		h->meta = spv_at(metas, i);
		hits->push(h);
	}

	hits->sort(hit_cmp, NULL);
	out = Strv::create();
	for (i = 0; i < hits->len && (int64_t)i < n; i++) {
		struct hit *h = static_cast<struct hit*>(hits->items[i]);

		out->push(sp_fmt("[%s · %s · %s]\n%s", meta_text(h->meta, "ts", "?"),
					 meta_text(h->meta, "role", "?"),
					 meta_text(h->meta, "project",
						   meta_text(h->meta, "checkout", "?")),
					 sp_cpslice(h->doc, 0, 400)));
	}

	return out->len ? sp_join("\n\n", out) : sp_strdup("(no match)");
}

/**
 * @brief Runs one operation on the store, under the store's history lock.
 *
 * Only history operations take this lock; corpus retrieval is unchanged.
 *
 * @param db_path  Directory of the vector store.
 * @param run      The operation.
 * @param op       Its arguments.
 * @return What run returns; NULL with a pending error on failure.
 */

static char *locked(const char *db_path, char *(*run)(VectorStore *db, const struct history_op *op),
		    const struct history_op *op)
{
	VectorStore *db = NULL;
	char *result = NULL;
	int fd;

	if (sp_fs_makedirs(db_path, 0777, true) < 0)
		return NULL;

	fd = sp_fd_open(sp_path_join(db_path, ".history-index.lock", NULL),
			O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd < 0)
		return NULL;

	/* A store of its own, opened afresh, holds no other session's stale state. */

	if (sp_fd_flock(fd, LOCK_EX) == 0) {
		db = VectorStore::open(db_path);
		if (db)
			result = run(db, op);
	}

	{
		struct sp_err_state *err = sp_err_fetch();

		VectorStore::close(db);
		sp_fd_close(fd);
		sp_err_restore(err);
	}

	return result;
}

/**
 * @brief Indexes one archive record for history search.
 *
 * @param db_path  Directory of the vector store.
 * @param rec      The record: "ts", "role", "content".
 * @param project  Project the record belongs to.
 * @return 0; -1 with a pending error on failure.
 * @exception Exception when the vector store fails.
 */

int history_index_add(const char *db_path, const sp_val *rec, const char *project)
{
	struct history_op op = { .rec = rec, .text = project };

	return locked(db_path, add, &op) ? 0 : -1;
}

/**
 * @brief Removes the history-index entries whose text matches a pattern.
 *
 * Prunes the search index only: the append-only archive on disk is never
 * touched.
 *
 * @param db_path  Directory of the vector store.
 * @param pattern  Regular expression, matched without regard to case.
 * @return A report of what was removed, or "(history index empty)"; NULL with
 *         a pending error on failure.
 * @exception ValueError when the pattern is not a valid regular expression.
 * @exception Exception when the vector store fails.
 */

char *history_index_forget(const char *db_path, const char *pattern)
{
	struct history_op op = { .text = pattern };

	return locked(db_path, forget, &op);
}

/**
 * @brief Searches the history archive.
 *
 * Over-fetches, drops the query echoing itself and duplicates, and ranks the
 * entries holding real tool output first.
 *
 * @param db_path  Directory of the vector store.
 * @param query    What to look for.
 * @param n        Entries returned at most.
 * @return The entries, each headed by its timestamp, role and project, or a
 *         one-line message when there is nothing; NULL with a pending error
 *         on failure.
 * @exception Exception when the vector store fails.
 */

char *history_index_search(const char *db_path, const char *query, int64_t n)
{
	struct history_op op = { .text = query, .n = n };

	return locked(db_path, search, &op);
}
