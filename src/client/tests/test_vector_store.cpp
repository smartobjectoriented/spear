/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the vector store: collection semantics, filters, persistence,
 * recall of the graph against an exhaustive scan, rebuilds, export, and a
 * writer killed in the middle of an update.
 *
 * Linked without the embedding module: the endpoint function below stands in
 * for it, and the tests that embed texts install their own function.
 */

#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <common/sp.h>
#include <common/sp_test.h>
#include <client/retrieval/embedding.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_fs.h>

static char *base;

/**
 * @brief Refuses to embed: the store's default model is not reachable here.
 *
 * @param texts      Unused.
 * @param semantics  Unused.
 * @param progress   Unused.
 * @return NULL with a pending EmbeddingEndpointError.
 */

struct vector_store_vectors *embedding_endpoint_embed(const struct sp_strv *texts,
						      const sp_val *semantics, bool progress)
{
	return static_cast<struct vector_store_vectors*>(sp_raise(&RuntimeError, "no embedding endpoint in this test"));
}

/**
 * @brief Gives a fresh directory for one test.
 *
 * @param name  Name of the test.
 * @return The path, not created.
 */

static char *tdir(const char *name)
{
	return sp_fmt("%s/%s", base, name);
}

/**
 * @brief Embeds a text as the counts of a few letters, deterministically.
 *
 * @param ctx    Unused.
 * @param texts  Texts.
 * @param dim    Receives 4.
 * @return The vectors.
 */

static float *letter_embed(void *ctx, const struct sp_strv *texts, size_t *dim)
{
	float *out = static_cast<float*>(sp_alloc_atomic(texts->len * 4 * sizeof(float) + 1));
	size_t i;

	*dim = 4;
	for (i = 0; i < texts->len; i++) {
		const char *p;

		memset(out + i * 4, 0, 4 * sizeof(float));
		for (p = texts->items[i]; *p; p++)
			if (*p >= 'a' && *p <= 'd')
				out[i * 4 + (*p - 'a')] += 1;
	}

	return out;
}

/**
 * @brief Fills vectors with uniform values from a seeded generator.
 *
 * @param n     Vectors.
 * @param dim   Components.
 * @param seed  Seed.
 * @return n * dim values.
 */

static float *random_vectors(size_t n, size_t dim, unsigned seed)
{
	float *v = static_cast<float*>(sp_alloc_atomic(n * dim * sizeof(float)));
	size_t i;

	srand(seed);
	for (i = 0; i < n * dim; i++)
		v[i] = (float)rand() / (float)RAND_MAX - 0.5f;

	return v;
}

/**
 * @brief Gives the ids "<prefix><first>" to "<prefix><first + n - 1>".
 *
 * @param prefix  Prefix.
 * @param first   First number.
 * @param n       Count.
 * @return The ids.
 */

static struct sp_strv *make_ids(const char *prefix, size_t first, size_t n)
{
	struct sp_strv *ids = sp_strv_new();
	size_t i;

	for (i = 0; i < n; i++)
		sp_strv_push(ids, sp_fmt("%s%zu", prefix, first + i));

	return ids;
}

/**
 * @brief Collection creation, lookup, errors, persistence and the result shape.
 */

static void test_basics(void)
{
	char *d = tdir("basics");
	struct vector_store *s = vector_store_open(d);
	struct vector_collection *c, *c2;
	float emb[6] = { 1, 0, 0, 1, 1, 1 };
	sp_val *r, *md;
	struct sp_vec *all;

	SP_EXPECT(s != NULL);
	SP_EXPECT(vector_store_exists(d));
	c = vector_store_create_collection(s, "abc", spv_dict_of("hnsw:space", spv_str("cosine"),
								 NULL));
	SP_EXPECT(c != NULL);
	SP_EXPECT(vector_collection_space(c) == VECTOR_STORE_SPACE_COSINE);
	md = spv_list_of(2, spv_dict_of("k", spv_int(1), "s", spv_str("x"), NULL),
			 spv_dict_of("k", spv_int(2), "t", spv_bool(true), NULL));
	SP_EXPECT_INT(vector_collection_add(c, sp_strv_of("a", "b", "c", NULL),
					    sp_strv_of("hello world", "foo bar", NULL, NULL), md, emb, 2),
		      -1);
	sp_err_clear();
	SP_EXPECT_INT(vector_collection_add(c, sp_strv_of("a", "b", "c", NULL), NULL, md, emb, 2), -1);
	SP_EXPECT_STR(sp_err_msg(), "Unequal lengths for fields: ids: 3, embeddings: 3, metadatas: 2 "
				    "in add.");
	sp_err_clear();
	{
		struct sp_strv *docs = sp_strv_of("hello world", "foo bar", NULL);

		sp_strv_push(docs, NULL);
		spv_append(md, NULL);
		SP_EXPECT_INT(vector_collection_add(c, sp_strv_of("a", "b", "c", NULL), docs, md, emb, 2),
			      0);
	}

	SP_EXPECT_INT(vector_collection_count(c), 3);
	r = vector_collection_get(c, NULL);
	SP_EXPECT_STR(sp_json_dumps(r), "{\"ids\": [\"a\", \"b\", \"c\"], \"embeddings\": null, "
		      "\"documents\": [\"hello world\", \"foo bar\", null], \"uris\": null, "
		      "\"included\": [\"metadatas\", \"documents\"], \"data\": null, \"metadatas\": "
		      "[{\"k\": 1, \"s\": \"x\"}, {\"k\": 2, \"t\": true}, null]}");

	SP_EXPECT(vector_store_create_collection(s, "abc", NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "Collection [abc] already exists");
	SP_EXPECT(sp_err_is(&InternalError));
	sp_err_clear();
	SP_EXPECT(vector_store_get_collection(s, "nope") == NULL);
	SP_EXPECT(sp_err_is(&NotFoundError));
	SP_EXPECT_STR(sp_err_msg(), "Collection [nope] does not exist");
	sp_err_clear();
	SP_EXPECT(vector_store_create_collection(s, "a", NULL) == NULL);
	SP_EXPECT(sp_err_is(&InvalidArgumentError));
	sp_err_clear();
	SP_EXPECT(vector_collection_add(c, sp_strv_of("q", NULL), NULL, NULL,
					SP_ARRAY(float, { 1, 2, 3 }), 3) < 0);
	SP_EXPECT_STR(sp_err_msg(), "Collection expecting embedding with dimension of 2, got 3");
	sp_err_clear();
	SP_EXPECT(vector_collection_add(c, sp_strv_of("q", "q", NULL), NULL, NULL,
					SP_ARRAY(float, { 1, 2, 3, 4 }), 2) < 0);
	SP_EXPECT_STR(sp_err_msg(), "Expected IDs to be unique, found duplicates of: q in add.");
	sp_err_clear();

	vector_store_close(s);
	s = vector_store_open(d);
	c2 = vector_store_get_collection(s, "abc");
	SP_EXPECT(c2 != NULL);
	SP_EXPECT_INT(vector_collection_count(c2), 3);
	SP_EXPECT_STR(spv_as_str(spv_get(vector_collection_metadata(c2), "hnsw:space")), "cosine");
	r = vector_collection_query(c2, SP_TEMP(struct vector_store_query_opts, {
		.query_embeddings = SP_ARRAY(float, { 1, 0 }), .n_queries = 1, .dim = 2, .n_results = 10 }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[[\"a\", \"c\", \"b\"]]");
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "distances")),
		      "[[0.0, 0.2928932309150696, 1.0]]");
	SP_EXPECT(vector_store_get_or_create_collection(s, "abc", NULL) == c2);
	all = vector_store_list_collections(s);
	SP_EXPECT_INT(all->len, 1);
	SP_EXPECT_INT(vector_store_delete_collection(s, "abc"), 0);
	SP_EXPECT_INT(vector_collection_count(c2), -1);
	SP_EXPECT(sp_err_is(&NotFoundError));
	sp_err_clear();
	vector_store_close(s);
}

/**
 * @brief Upsert merging, add keeping existing records, filters and deletion.
 */

static void test_filters(void)
{
	struct vector_store *s = vector_store_open(tdir("filters"));
	struct vector_collection *c = vector_store_create_collection(s, "filt", NULL);
	sp_val *r;
	struct sp_strv *docs = sp_strv_of("hello world", "foo bar", NULL);

	sp_strv_push(docs, NULL);
	vector_collection_add(c, sp_strv_of("a", "b", "c", NULL), docs,
			      spv_list_of(3, spv_dict_of("k", spv_int(1), "s", spv_str("x"), NULL),
					  spv_dict_of("k", spv_int(2), "t", spv_bool(true), NULL), NULL),
			      SP_ARRAY(float, { 1, 0, 0, 1, 1, 1 }), 2);

	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where = sp_json_loads("{\"k\": {\"$ne\": 1}}") }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"b\", \"c\"]");
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where = sp_json_loads("{\"t\": 1}") }));
	SP_EXPECT_INT(spv_len(spv_get(r, "ids")), 0);
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where = sp_json_loads("{\"k\": {\"$eq\": 1.0}}") }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"a\"]");
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where = sp_json_loads("{\"$or\": [{\"k\": {\"$gte\": 2}}, {\"s\": \"x\"}]}") }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"a\", \"b\"]");
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where = sp_json_loads("{\"k\": {\"$nin\": [1]}}") }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"b\", \"c\"]");
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where_document = sp_json_loads("{\"$contains\": \"ar\"}") }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"b\"]");
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where_document = sp_json_loads("{\"$contains\": \"o w\"}") }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"a\"]");
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where_document = sp_json_loads("{\"$contains\": \"O W\"}") }));
	SP_EXPECT_INT(spv_len(spv_get(r, "ids")), 0);
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where_document = sp_json_loads("{\"$not_contains\": \"hello\"}") }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"b\", \"c\"]");
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, { .limit = 1, .offset = 1 }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"b\"]");
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.include = VECTOR_STORE_INCLUDE_NOTHING }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "included")), "[]");
	SP_EXPECT(spv_get(r, "documents") == NULL);
	SP_EXPECT(vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where = sp_json_loads("{\"k\": {\"$gt\": \"a\"}}") })) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "Expected operand value to be an int or a float for operator "
				    "$gt, got a in get.");
	sp_err_clear();
	SP_EXPECT(vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.where = sp_json_loads("{\"k\": 1, \"j\": 2}") })) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "Expected where to have exactly one operator, got {'k': 1, "
				    "'j': 2} in get.");
	sp_err_clear();

	vector_collection_upsert(c, sp_strv_of("a", NULL), sp_strv_of("new", NULL),
				 spv_list_of(1, spv_dict_of("z", spv_int(5), NULL)),
				 SP_ARRAY(float, { 0.5f, 0.5f }), 2);
	vector_collection_add(c, sp_strv_of("a", NULL), sp_strv_of("dup", NULL), NULL,
			      SP_ARRAY(float, { 9, 9 }), 2);
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.ids = sp_strv_of("a", "zz", NULL),
		.include = VECTOR_STORE_INCLUDE_METADATAS | VECTOR_STORE_INCLUDE_DOCUMENTS |
			   VECTOR_STORE_INCLUDE_EMBEDDINGS }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "documents")), "[\"new\"]");
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "metadatas")), "[{\"k\": 1, \"s\": \"x\", \"z\": 5}]");
	SP_EXPECT(vector_store_result_embeddings(r) &&
		  vector_store_result_embeddings(r)->data[0] == 0.5f);
	SP_EXPECT_INT(vector_collection_count(c), 3);

	r = vector_collection_query(c, SP_TEMP(struct vector_store_query_opts, {
		.query_embeddings = SP_ARRAY(float, { 1, 0 }), .n_queries = 1, .dim = 2, .n_results = 2,
		.where = sp_json_loads("{\"k\": 2}") }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[[\"b\"]]");

	SP_EXPECT_INT(vector_collection_delete(c, sp_strv_of("b", "nope", NULL), NULL, NULL), 0);
	SP_EXPECT_INT(vector_collection_delete(c, NULL, sp_json_loads("{\"z\": 5}"), NULL), 0);
	SP_EXPECT_INT(vector_collection_count(c), 1);
	r = vector_collection_get(c, NULL);
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[\"c\"]");
	SP_EXPECT(vector_collection_delete(c, NULL, NULL, NULL) < 0);
	sp_err_clear();

	vector_store_set_embedding_function(s, letter_embed, NULL);
	c = vector_store_create_collection(s, "texts", NULL);
	SP_EXPECT_INT(vector_collection_add(c, sp_strv_of("x", "y", NULL),
					    sp_strv_of("aaa", "bbb", NULL), NULL, NULL, 0), 0);
	r = vector_collection_query(c, SP_TEMP(struct vector_store_query_opts, {
		.query_texts = sp_strv_of("ab b", NULL), .n_results = 1 }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[[\"y\"]]");
	SP_EXPECT_INT(vector_collection_modify(c, "renamed", NULL), 0);
	SP_EXPECT(vector_store_get_collection(s, "renamed") == c);
	SP_EXPECT(vector_store_get_collection(s, "texts") == NULL);
	sp_err_clear();
	vector_store_close(s);
}

/**
 * @brief Compares the graph's answers with an exhaustive scan.
 *
 * @param space  Distance metadata value.
 * @return The recall at 10 over the queries.
 */

static double recall_for(const char *space)
{
	enum { N = 30000, DIM = 24, Q = 50, K = 10 };
	struct vector_store *s = vector_store_open(tdir(sp_cat("recall-", space, NULL)));
	struct vector_collection *c = vector_store_create_collection(
		s, sp_cat("rec-", space, NULL), spv_dict_of("hnsw:space", spv_str(space), NULL));
	float *data = random_vectors(N, DIM, 7);
	float *queries = random_vectors(Q, DIM, 99);
	size_t i, j, hits = 0, step = 5000;
	sp_val *r;

	for (i = 0; i < N; i += step)
		vector_collection_add(c, make_ids("v", i, step), NULL, NULL, data + i * DIM, DIM);

	r = vector_collection_query(c, SP_TEMP(struct vector_store_query_opts, {
		.query_embeddings = queries, .n_queries = Q, .dim = DIM, .n_results = K,
		.include = VECTOR_STORE_INCLUDE_DISTANCES }));
	for (i = 0; i < Q; i++) {
		const float *q = queries + i * DIM;
		float best[K];
		size_t bi[K], n = 0, l;
		sp_val *got = spv_at(spv_get(r, "ids"), (int64_t)i);

		for (j = 0; j < N; j++) {
			const float *v = data + j * DIM;
			float d = 0, dot = 0, nq = 0, nv = 0;
			size_t pos;

			for (l = 0; l < DIM; l++) {
				d += (q[l] - v[l]) * (q[l] - v[l]);
				dot += q[l] * v[l];
				nq += q[l] * q[l];
				nv += v[l] * v[l];
			}

			if (sp_streq(space, "cosine"))
				d = 1 - dot / sqrtf(nq * nv);
			else if (sp_streq(space, "ip"))
				d = 1 - dot;

			if (n == K && d >= best[K - 1])
				continue;

			pos = n < K ? n++ : K - 1;
			while (pos > 0 && best[pos - 1] > d) {
				best[pos] = best[pos - 1];
				bi[pos] = bi[pos - 1];
				pos--;
			}
			best[pos] = d;
			bi[pos] = j;
		}

		for (j = 0; j < K; j++)
			if (spv_contains_str(got, sp_fmt("v%zu", bi[j])))
				hits++;
	}

	vector_store_close(s);

	return (double)hits / (Q * K);
}

/**
 * @brief Recall of the graph search in the three spaces.
 */

static void test_recall(void)
{
	double l2 = recall_for("l2"), cosine = recall_for("cosine"), ip = recall_for("ip");

	fprintf(stderr, "recall@10: l2 %.3f cosine %.3f ip %.3f\n", l2, cosine, ip);
	SP_EXPECT(l2 >= 0.95);
	SP_EXPECT(cosine >= 0.95);
	SP_EXPECT(ip >= 0.90);
}

/**
 * @brief Deleting more than a quarter switches to a rebuilt generation.
 */

static void test_rebuild(void)
{
	enum { N = 2000, DIM = 8 };
	char *d = tdir("rebuild");
	struct vector_store *s = vector_store_open(d);
	struct vector_collection *c = vector_store_create_collection(s, "reb", NULL);
	float *data = random_vectors(N, DIM, 3);
	struct sp_strv *ids = make_ids("r", 0, N);
	struct stat st;
	sp_val *r;

	vector_collection_add(c, ids, NULL, NULL, data, DIM);
	SP_EXPECT_INT(vector_collection_delete(c, sp_strv_slice(ids, 0, N / 2), NULL, NULL), 0);
	SP_EXPECT_INT(vector_collection_count(c), N / 2);
	SP_EXPECT(stat(sp_fmt("%s/%s/index-1", d, vector_collection_id(c)), &st) == 0);
	SP_EXPECT(stat(sp_fmt("%s/%s/index-0", d, vector_collection_id(c)), &st) != 0);
	r = vector_collection_query(c, SP_TEMP(struct vector_store_query_opts, {
		.query_embeddings = data + (N - 1) * DIM, .n_queries = 1, .dim = DIM, .n_results = 3 }));
	SP_EXPECT_STR(spv_as_str(spv_at(spv_at(spv_get(r, "ids"), 0), 0)), sp_fmt("r%d", N - 1));
	r = vector_collection_query(c, SP_TEMP(struct vector_store_query_opts, {
		.query_embeddings = data, .n_queries = 1, .dim = DIM, .n_results = 1 }));
	SP_EXPECT(!spv_contains_str(spv_at(spv_get(r, "ids"), 0), "r0"));
	vector_store_close(s);
}

/**
 * @brief Kills a writer at a random moment and checks the store afterwards.
 *
 * @param round  Number of the attempt, which also seeds the timing.
 */

static void killed_writer_round(int round)
{
	enum { DIM = 16, BATCH = 3000, MAX = 60000 };
	char *d = tdir(sp_fmt("killed-%d", round));
	float *data = random_vectors(MAX, DIM, 11);
	struct vector_store *s;
	struct vector_collection *c;
	pid_t pid;
	int status;
	int64_t count, i;
	sp_val *r, *ids;
	size_t found = 0;

	pid = fork();
	if (pid == 0) {
		struct vector_store *ws = vector_store_open(d);
		struct vector_collection *wc = vector_store_get_or_create_collection(ws, "kill", NULL);
		size_t at;

		for (at = 0; at + BATCH <= MAX; at += BATCH)
			vector_collection_add(wc, make_ids("k", at, BATCH), NULL, NULL, data + at * DIM,
					      DIM);
		_exit(0);
	}

	usleep(1500000 + (useconds_t)round * 650000);
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);

	s = vector_store_open(d);
	c = vector_store_get_collection(s, "kill");
	if (!c) {
		sp_err_clear();
		fprintf(stderr, "round %d: killed before the collection existed\n", round);

		return;
	}

	{
		FILE *f = fopen(sp_fmt("%s/%s/index-0/graph.bin", d, vector_collection_id(c)), "rb");
		uint32_t dirty = 0;

		if (f && fseek(f, 36, SEEK_SET) == 0 && fread(&dirty, 4, 1, f) == 1)
			fprintf(stderr, "round %d: graph left %s\n", round, dirty ? "dirty" : "clean");

		if (f)
			fclose(f);
	}

	count = vector_collection_count(c);
	r = vector_collection_get(c, SP_TEMP(struct vector_store_get_opts, {
		.include = VECTOR_STORE_INCLUDE_NOTHING }));
	ids = spv_get(r, "ids");
	SP_EXPECT_INT((int64_t)spv_len(ids), count);
	SP_EXPECT_INT(count % BATCH, 0);
	fprintf(stderr, "round %d: %lld records survived\n", round, (long long)count);

	SP_EXPECT_INT(vector_collection_add(c, make_ids("k", (size_t)count, BATCH), NULL, NULL,
					    data + count * DIM, DIM), 0);
	count += BATCH;
	SP_EXPECT_INT(vector_collection_count(c), count);
	for (i = 0; i < count; i += 97) {
		r = vector_collection_query(c, SP_TEMP(struct vector_store_query_opts, {
			.query_embeddings = data + i * DIM, .n_queries = 1, .dim = DIM, .n_results = 1,
			.include = VECTOR_STORE_INCLUDE_DISTANCES }));
		if (sp_streq(spv_as_str(spv_at(spv_at(spv_get(r, "ids"), 0), 0)),
			     sp_fmt("k%lld", (long long)i)))
			found++;
	}

	SP_EXPECT(found * 100 >= (size_t)((count + 96) / 97) * 98);
	vector_store_close(s);
}

/**
 * @brief A writer killed mid-update leaves a store that reads and writes on.
 */

static void test_killed_writer(void)
{
	int round;

	for (round = 0; round < 4; round++)
		killed_writer_round(round);
}

/**
 * @brief A read-only handle and an export see what a writer committed.
 */

static void test_readonly_export(void)
{
	char *d = tdir("export"), *out = tdir("export-out");
	struct vector_store *s = vector_store_open(d), *ro, *copy;
	struct vector_collection *c = vector_store_create_collection(s, "keep", NULL), *rc;
	sp_val *counts, *r;

	vector_store_create_collection(s, "drop", NULL);
	vector_collection_add(c, sp_strv_of("a", "b", NULL), sp_strv_of("alpha", "beta", NULL), NULL,
			      SP_ARRAY(float, { 1, 2, 3, 4 }), 2);
	vector_store_close(s);
	ro = vector_store_open_readonly(d);
	rc = vector_store_get_collection(ro, "keep");
	SP_EXPECT_INT(vector_collection_count(rc), 2);
	SP_EXPECT(vector_collection_delete(rc, sp_strv_of("a", NULL), NULL, NULL) < 0);
	SP_EXPECT(sp_err_is(&PermissionError));
	sp_err_clear();
	vector_store_close(ro);

	counts = vector_store_export(d, out, sp_strv_of("keep", "missing", NULL));
	SP_EXPECT_STR(sp_json_dumps(counts), "{\"keep\": 2}");
	copy = vector_store_open(out);
	SP_EXPECT_INT(vector_store_list_collections(copy)->len, 1);
	r = vector_collection_query(vector_store_get_collection(copy, "keep"),
				    SP_TEMP(struct vector_store_query_opts, {
					    .query_embeddings = SP_ARRAY(float, { 3, 4 }), .n_queries = 1,
					    .dim = 2, .n_results = 1 }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "documents")), "[[\"beta\"]]");
	SP_EXPECT(vector_store_export(d, out, sp_strv_of("keep", NULL)) == NULL);
	SP_EXPECT(sp_err_is(&RuntimeError));
	sp_err_clear();
	vector_store_close(copy);
}

/**
 * @brief Runs the tests in a scratch directory.
 *
 * @return 0 when every check passed.
 */

/**
 * @brief The store directory, and the former name a tree may still use.
 */

static void test_dir_in(void)
{
	char *parent = sp_path_join(base, "dir_in", NULL);

	/* A legacy directory counts only when it holds a store, not a ChromaDB index. */

	sp_fs_makedirs(sp_path_join(parent, VECTOR_STORE_LEGACY_DIR, NULL), 0777, true);
	SP_EXPECT_STR(vector_store_dir_in(parent), sp_path_join(parent, "vector-store", NULL));
	vector_store_close(vector_store_open(sp_path_join(parent, VECTOR_STORE_LEGACY_DIR, NULL)));
	SP_EXPECT_STR(vector_store_dir_in(parent), sp_path_join(parent, "chromadb", NULL));
	sp_fs_makedirs(sp_path_join(parent, VECTOR_STORE_DIR, NULL), 0777, true);
	SP_EXPECT_STR(vector_store_dir_in(parent), sp_path_join(parent, "vector-store", NULL));
	SP_EXPECT_STR(vector_store_dir_in(base), sp_path_join(base, "vector-store", NULL));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	char *tmpl = sp_fmt("%s/test_vector_store.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	int rc;

	sp_init();
	base = mkdtemp(tmpl);
	SP_RUN(test_dir_in);
	SP_RUN(test_basics);
	SP_RUN(test_filters);
	SP_RUN(test_rebuild);
	SP_RUN(test_readonly_export);
	SP_RUN(test_recall);
	SP_RUN(test_killed_writer);
	rc = sp_test_report();
	if (!getenv("KEEP") && system(sp_cat("rm -rf '", base, "'", NULL)) != 0)
		fprintf(stderr, "could not remove %s\n", base);

	return rc;
}
