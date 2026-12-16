/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * History-index operations, run in a process of their own.
 *
 * The JSONL archive remains authoritative. The operations on its search index
 * are serialised across fresh workers, and a crash in the vector store cannot
 * end the interactive session.
 */

#include <client/cli/archive_worker.h>

#include <client/retrieval/vector_store.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

/**
 * @brief Embeds one archive record for history search.
 *
 * The content is cut at 1500 characters, and a record shorter than 40 is not
 * indexed. The entry's id derives from the timestamp and the first 80
 * characters, so indexing a record again replaces it.
 *
 * @param db       The vector store.
 * @param rec      The record: "ts", "role", "content".
 * @param project  Project the record belongs to.
 * @return 0, or -1 with a pending error.
 * @exception Exception when the vector store fails.
 */

int archive_worker_archive_index(VectorStore *db, const sp_val *rec, const char *project)
{
	const char *content = sp_cpslice(spv_str_or(spv_get(rec, "content"), ""), 0, 1500);
	VectorCollection *coll;
	sp_val *ts, *meta;
	char *rid;

	if (sp_cplen(content) < 40)
		return 0;

	coll = VectorStore::get_or_create_collection(
		db, ARCHIVE_WORKER_ARCHIVE_COLLECTION, spv_dict_of("hnsw:space", spv_str("cosine"), NULL));
	if (!coll)
		return -1;

	ts = spv_has(rec, "ts") ? spv_get(rec, "ts") : spv_str("");
	rid = sp_slice(sp_md5_hex(sp_cat(spv_str_or(ts, ""), sp_cpslice(content, 0, 80), NULL)), 0,
		       16);
	meta = spv_dict_of("ts", ts,
			   "role", spv_has(rec, "role") ? spv_get(rec, "role") : spv_str(""),
			   "project", spv_str(project), NULL);

	return coll->upsert(Strv::of(rid, NULL), Strv::of(content, NULL),
					spv_list_of(1, meta), NULL, 0);
}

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
			     ARCHIVE_WORKER_ARCHIVE_COLLECTION))
			*found = true;

	return 0;
}

/**
 * @brief Removes the archive-search entries whose text matches a pattern.
 *
 * Prunes the search index only: the append-only archive on disk is never
 * touched.
 *
 * @param db       The vector store.
 * @param pattern  Regular expression, matched without regard to case.
 * @return A report of what was removed, or "(history index empty)"; NULL with
 *         a pending error on failure.
 * @exception ValueError when the pattern is not a valid regular expression.
 * @exception Exception when the vector store fails.
 */

char *archive_worker_archive_forget(VectorStore *db, const char *pattern)
{
	struct vector_store_get_opts opts = { .include = VECTOR_STORE_INCLUDE_DOCUMENTS };
	VectorCollection *coll;
	Strv *ids, *docs, *victims;
	Re *rx;
	sp_val *got;
	int64_t count;
	bool found;
	size_t i;

	if (has_archive(db, &found) < 0)
		return NULL;

	if (!found)
		return sp_strdup("(history index empty)");

	coll = VectorStore::get_collection(db, ARCHIVE_WORKER_ARCHIVE_COLLECTION);
	if (!coll)
		return NULL;

	got = VectorCollection::get(coll, &opts);
	if (!got)
		return NULL;

	rx = Re::compile(pattern, SP_RE_I);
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
 * @param db     The vector store.
 * @param query  What to look for.
 * @param n      Entries returned at most (5 by default).
 * @return The entries, each headed by its timestamp, role and project, or a
 *         one-line message when there is nothing; NULL with a pending error
 *         on failure.
 * @exception Exception when the vector store fails.
 */

char *archive_worker_archive_search(VectorStore *db, const char *query, int64_t n)
{
	struct vector_store_query_opts opts = { 0 };
	VectorCollection *coll;
	Set *seen;
	Vec *hits;
	Strv *out;
	sp_val *r, *docs, *metas, *dists;
	int64_t count;
	bool found;
	size_t i;

	if (has_archive(db, &found) < 0)
		return NULL;

	if (!found)
		return sp_strdup("(history index empty)");

	coll = VectorStore::get_collection(db, ARCHIVE_WORKER_ARCHIVE_COLLECTION);
	if (!coll)
		return NULL;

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

	opts.query_texts = Strv::of(query, NULL);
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
 * @brief Reads a required key of the request.
 *
 * @param request  The request dict.
 * @param key      Key.
 * @return The value; NULL with a pending KeyError when it is absent.
 * @exception KeyError when the key is absent.
 */

static sp_val *required(const sp_val *request, const char *key)
{
	if (!spv_has(request, key))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'%s'", key));

	return spv_get(request, key);
}

/**
 * @brief Serves one request under the store's lock and prints its answer.
 *
 * @return 0; -1 with a pending error on failure.
 */

static int serve(void)
{
	char *text = sp_stdin_read();
	sp_val *request, *path_v, *action_v;
	VectorStore *db;
	const char *path, *action;
	char *result = NULL;
	int fd;

	if (!text)
		return -1;

	request = sp_json_loads(text);
	if (!request && sp_err())
		return -1;

	path_v = required(request, "db_path");
	if (!path_v)
		return -1;

	path = spv_as_str(path_v);
	if (sp_fs_makedirs(path, 0777, true) < 0)
		return -1;

	/*
	 * A fresh store per operation avoids stale process-local state. Only
	 * history operations take this lock; corpus retrieval is unchanged.
	 */

	fd = sp_fd_open(sp_path_join(path, ".history-index.lock", NULL),
			O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd < 0)
		return -1;

	if (sp_fd_flock(fd, LOCK_EX) < 0)
		goto fail;

	db = VectorStore::open(path);
	if (!db)
		goto fail;

	action_v = required(request, "action");
	if (!action_v)
		goto fail;

	action = spv_as_str(action_v);
	if (sp_streq(action, "index")) {
		sp_val *rec = required(request, "record");
		sp_val *project = rec ? required(request, "project") : NULL;

		if (!project || archive_worker_archive_index(db, rec, spv_as_str(project)) < 0)
			goto fail;

		result = (char*)"";
	} else if (sp_streq(action, "search")) {
		sp_val *query = required(request, "query");
		sp_val *n = query ? required(request, "n") : NULL;

		if (!n)
			goto fail;

		result = archive_worker_archive_search(db, spv_as_str(query), spv_as_int(n, 5));
	} else if (sp_streq(action, "forget")) {
		sp_val *pattern = required(request, "pattern");

		if (!pattern)
			goto fail;

		result = archive_worker_archive_forget(db, spv_as_str(pattern));
	} else {
		sp_raise(&ValueError, "unknown history-index operation");
	}

	if (!result)
		goto fail;

	sp_print("%s", sp_json_dumps_ex(spv_dict_of("result", spv_str(result), NULL),
					SP_JSON_UNICODE, -1));
	sp_fd_close(fd);

	return 0;

fail:
	{
		struct sp_err_state *err = sp_err_fetch();

		sp_fd_close(fd);
		sp_err_restore(err);
	}

	return -1;
}

/**
 * @brief Entry point of the history-index worker.
 *
 * Reads one JSON request on the standard input ("db_path", "action" and the
 * action's own keys), runs it under an exclusive lock on the store, and
 * prints {"result": text} on the standard output.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments; none is read.
 * @return The exit status: 0, or 1 when the request cannot be served.
 */

int archive_worker_main(int argc, char **argv)
{
	if (serve() < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}
