/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Embedder bake-off, measured on the retrieval question set.
 *
 * The chunks already indexed in the source collection are embedded again by
 * each candidate, so the chunking is identical from one candidate to the
 * next and only the embedder is measured. Vectors come from the embedding
 * endpoint; results go into `bench_<tag>` collections, never production.
 */

#include <math.h>
#include <pthread.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_search.h>
#include <client/eval/bench_embedders.h>
#include <client/retrieval/embedding.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

static pthread_once_t once = PTHREAD_ONCE_INIT;
static struct sp_map *models;
static const char *source;
static const char *questions;

/**
 * @brief Reads the environment once and fills the table of candidates.
 */

static void init(void)
{
	static const struct {
		const char *name;
		struct bench_embedders_model model;
	} table[] = {
		{ EMBEDDING_DEFAULT, { "", "", false } },
		{ "BAAI/bge-m3", { "", "", false } },
		{ "intfloat/multilingual-e5-large", { "passage: ", "query: ", false } },
		{ "jinaai/jina-embeddings-v2-base-code", { "", "", true } },
	};
	size_t i;

	source = sp_strdup(sp_env_get("SPEAR_EVAL_COLLECTION", ""));
	questions = sp_strdup(sp_env_get("SPEAR_EVAL_QUESTIONS", ""));
	models = sp_map_new();

	for (i = 0; i < SP_ARRAY_LEN(table); i++)
		sp_map_set(models, table[i].name, (void *)&table[i].model);
}

/**
 * @brief Gives the directory this bench keeps its result file in.
 *
 * @return The eval directory of the application tree.
 */

const char *bench_embedders_here(void)
{
	static const char *here;

	if (!here)
		here = sp_app_file("eval");

	return here;
}

/**
 * @brief Gives the collection whose chunks are embedded again.
 *
 * @return SPEAR_EVAL_COLLECTION as first read, "" when unset.
 */

const char *bench_embedders_source(void)
{
	pthread_once(&once, init);

	return source;
}

/**
 * @brief Gives the file of the question set.
 *
 * @return SPEAR_EVAL_QUESTIONS as first read, "" when unset.
 */

const char *bench_embedders_questions(void)
{
	pthread_once(&once, init);

	return questions;
}

/**
 * @brief Gives the file the scores of every candidate accumulate in.
 *
 * @return bench_results.json under bench_embedders_here().
 */

const char *bench_embedders_results(void)
{
	static const char *results;

	if (!results)
		results = sp_path_join(bench_embedders_here(), "bench_results.json", NULL);

	return results;
}

/**
 * @brief Gives the candidates, the reference EMBEDDING_DEFAULT ("store-default") first.
 *
 * @return The shared table, model name -> struct bench_embedders_model *;
 *         not to be modified.
 */

const struct sp_map *bench_embedders_models(void)
{
	pthread_once(&once, init);

	return models;
}

/**
 * @brief Looks a candidate up.
 *
 * @param model  Model name.
 * @return Its entry; NULL with a pending error when it is not a candidate.
 * @exception KeyError naming the model.
 */

static const struct bench_embedders_model *candidate(const char *model)
{
	const struct bench_embedders_model *entry = static_cast<const struct bench_embedders_model*>(sp_map_get(bench_embedders_models(), model));

	if (!entry)
		return static_cast<const struct bench_embedders_model*>(sp_raise(&KeyError, "%s", sp_repr(model)));

	return entry;
}

/**
 * @brief Derives the collection suffix of a model.
 *
 * @param model  Model name.
 * @return The name in lower case, every run of characters other than a-z and
 *         0-9 replaced by one dash, without leading or trailing dash, cut to
 *         40 characters.
 */

char *bench_embedders_tag(const char *model)
{
	char *tag = sp_re_sub_p("[^a-z0-9]+", 0, "-", sp_lower(model), 0);

	return sp_cpslice(sp_strip_chars(tag, "-"), 0, 40);
}

/**
 * @brief Opens the session's vector store.
 *
 * @return The store; NULL with a pending error on failure.
 */

static struct vector_store *open_store(void)
{
	return vector_store_open(chat_settings_db_path());
}

/**
 * @brief Reads every chunk of the source collection.
 *
 * @param ids        Receives the chunk identifiers.
 * @param documents  Receives the chunk texts, in the same order.
 * @param metadatas  Receives the list of the chunks' metadata dicts.
 * @return 0; -1 with a pending error when the collection cannot be read.
 */

int bench_embedders_source_chunks(struct sp_strv **ids, struct sp_strv **documents,
				  sp_val **metadatas)
{
	struct vector_store *store = open_store();
	struct vector_collection *col;
	sp_val *g;

	if (!store)
		return -1;

	col = vector_store_get_collection(store, bench_embedders_source());

	if (!col)
		return -1;

	g = vector_collection_get(col, SP_TEMP(struct vector_store_get_opts, {
		.include = VECTOR_STORE_INCLUDE_DOCUMENTS | VECTOR_STORE_INCLUDE_METADATAS }));

	if (!g)
		return -1;

	*ids = vector_store_result_strings(spv_get(g, "ids"));
	*documents = vector_store_result_strings(spv_get(g, "documents"));
	*metadatas = spv_get(g, "metadatas");

	return 0;
}

/**
 * @brief Gives the encoding semantics of a candidate for one side.
 *
 * @param model   Model name.
 * @param entry   Its entry.
 * @param prefix  Prefix of the side encoded.
 * @return The dict the embedding endpoint reads: unit vectors, batches of 16.
 */

static sp_val *semantics(const char *model, const struct bench_embedders_model *entry,
			 const char *prefix)
{
	return spv_dict_of("model", spv_str(model), "prefix", spv_str(prefix), "max_seq_length",
			   spv_int(EMBEDDING_MAX_SEQ), "normalize", spv_bool(true), "batch_size",
			   spv_int(16), "trust_remote_code", spv_bool(entry->trust_remote_code),
			   NULL);
}

/**
 * @brief Creates `bench_<tag>` with the candidate's embeddings.
 *
 * The reference model is already indexed: its collection is the source one
 * and nothing is built. For another model, an existing bench collection of
 * that name is replaced; chunks are added by batches of 500 under the cosine
 * metric.
 *
 * @param model    A key of bench_embedders_models().
 * @param seconds  Receives the time spent embedding, 0 for the reference.
 * @return The name of the collection to score; NULL with a pending error on
 *         failure.
 * @exception KeyError when the model is not a candidate.
 */

const char *bench_embedders_build(const char *model, double *seconds)
{
	const struct bench_embedders_model *entry = candidate(model);
	struct sp_strv *ids, *docs;
	struct vector_store_vectors *vecs;
	struct vector_collection *col;
	struct vector_store *client;
	sp_val *metas;
	const char *name;
	double t0, dt;
	size_t i;

	if (!entry)
		return NULL;

	name = sp_fmt("bench_%s", bench_embedders_tag(model));
	client = open_store();

	if (!client)
		return NULL;

	/* Already indexed: the reference is the source collection itself. */

	if (sp_streq(model, EMBEDDING_DEFAULT)) {
		*seconds = 0.0;

		return bench_embedders_source();
	}

	if (bench_embedders_source_chunks(&ids, &docs, &metas) < 0)
		return NULL;

	printf("  loading %s ...\n", model);
	fflush(stdout);
	t0 = sp_time_now();
	vecs = embedding_endpoint_embed(docs, semantics(model, entry, entry->doc_prefix), true);

	if (!vecs)
		return NULL;

	dt = sp_time_now() - t0;
	printf("  %zu chunks encoded in %.0f s (%.0f chunks/s), dim=%zu\n", docs->len, dt,
	       (double)docs->len / dt, vecs->dim);

	if (vector_store_delete_collection(client, name) < 0)
		sp_err_clear();

	col = vector_store_create_collection(
		client, name, spv_dict_of(VECTOR_STORE_SPACE_KEY, spv_str("cosine"), NULL));

	if (!col)
		return NULL;

	for (i = 0; i < ids->len; i += 500) {
		size_t j = i + 500 < ids->len ? i + 500 : ids->len;

		if (vector_collection_add(col, sp_strv_slice(ids, (int64_t)i, (int64_t)j),
					  sp_strv_slice(docs, (int64_t)i, (int64_t)j),
					  spv_slice(metas, (int64_t)i, (int64_t)j),
					  vector_store_vectors_at(vecs, i), vecs->dim) < 0)
			return NULL;
	}

	*seconds = dt;

	return name;
}

/**
 * @brief Orders lexical hits by decreasing definition score.
 *
 * @param a    First hit (sp_val * list [id, document, metadata, score]).
 * @param b    Second hit.
 * @param ctx  Unused.
 * @return Negative when a scores higher.
 */

static int compare_hits(const void *a, const void *b, void *ctx)
{
	int64_t x = spv_as_int(spv_at(static_cast<const sp_val*>(a), 3), 0), y = spv_as_int(spv_at(static_cast<const sp_val*>(b), 3), 0);

	return (x < y) - (x > y);
}

/**
 * @brief Retrieves for one question, on a supplied query vector.
 *
 * Follows the session's retrieval on one collection, but with the candidate's
 * query vector: the candidate is not the collection's embedding function.
 * With `hybrid`, the lexical hits of the query's identifier terms are fused
 * with the dense ranking. Chunks are counted against the context budget the
 * way a turn does, a chunk that would exceed it being skipped.
 *
 * @param col     Collection to search.
 * @param qvec    Query vector; NULL to let the collection embed the query.
 * @param dim     Number of components of `qvec`.
 * @param query   The question.
 * @param hybrid  Whether to add the lexical rankings.
 * @return The file paths of the chunks that fit in the context; NULL with a
 *         pending error on failure.
 */

struct sp_set *bench_embedders_retrieve(struct vector_collection *col, const float *qvec,
					size_t dim, const char *query, bool hybrid)
{
	int64_t top_k = CORPUS_SEARCH_TOP_K;
	struct sp_vec *lists = sp_vec_new();
	struct sp_map *pool = sp_map_new();
	struct sp_set *seen = sp_set_new();
	struct sp_strv *order, *dense_ids;
	sp_val *dense, *docs, *metas;
	int64_t total = 0;
	size_t i;

	if (!qvec)
		dense = vector_collection_query(col, SP_TEMP(struct vector_store_query_opts, {
			.query_texts = sp_strv_of(query, NULL), .n_results = top_k * 2,
			.include = VECTOR_STORE_INCLUDE_DOCUMENTS | VECTOR_STORE_INCLUDE_METADATAS }));
	else
		dense = vector_collection_query(col, SP_TEMP(struct vector_store_query_opts, {
			.query_embeddings = qvec, .n_queries = 1, .dim = dim,
			.n_results = top_k * 2,
			.include = VECTOR_STORE_INCLUDE_DOCUMENTS | VECTOR_STORE_INCLUDE_METADATAS }));

	if (!dense)
		return NULL;

	dense_ids = vector_store_result_strings(spv_at(spv_get(dense, "ids"), 0));
	docs = spv_at(spv_get(dense, "documents"), 0);
	metas = spv_at(spv_get(dense, "metadatas"), 0);

	for (i = 0; i < dense_ids->len; i++)
		sp_map_set(pool, dense_ids->items[i],
			   spv_list_of(2, spv_at(docs, (int64_t)i), spv_at(metas, (int64_t)i)));

	sp_vec_push(lists, dense_ids);

	if (hybrid) {
		struct sp_strv *terms = corpus_search_ident_terms(query, CORPUS_SEARCH_LEX_MAX_TERMS);

		for (i = 0; i < terms->len; i++) {
			struct sp_strv *hit_ids, *ranked_ids = sp_strv_new();
			sp_val *hit, *ranked = spv_list();
			size_t j;

			hit = vector_collection_get(col, SP_TEMP(struct vector_store_get_opts, {
				.where_document = spv_dict_of("$contains", spv_str(terms->items[i]),
							      NULL),
				.limit = CORPUS_SEARCH_LEX_SATURATION,
				.include = VECTOR_STORE_INCLUDE_DOCUMENTS |
					   VECTOR_STORE_INCLUDE_METADATAS}));

			if (!hit) {
				sp_err_clear();
				continue;
			}

			hit_ids = vector_store_result_strings(spv_get(hit, "ids"));

			if (!hit_ids->len || (int64_t)hit_ids->len >= CORPUS_SEARCH_LEX_SATURATION)
				continue;

			for (j = 0; j < hit_ids->len; j++) {
				sp_val *doc = spv_at(spv_get(hit, "documents"), (int64_t)j);
				sp_val *meta = spv_at(spv_get(hit, "metadatas"), (int64_t)j);

				spv_append(ranked,
					   spv_list_of(4, spv_str(hit_ids->items[j]), doc, meta,
						       spv_int(corpus_search_definition_score(
							       spv_str_or(doc, ""), meta,
							       terms->items[i]))));
			}

			spv_sort(ranked, compare_hits, NULL);
			ranked = spv_slice(ranked, 0, CORPUS_SEARCH_LEX_PER_TERM);

			for (j = 0; j < spv_len(ranked); j++) {
				sp_val *item = spv_at(ranked, (int64_t)j);
				const char *id = spv_as_str(spv_at(item, 0));

				if (!sp_map_has(pool, id))
					sp_map_set(pool, id,
						   spv_list_of(2, spv_at(item, 1), spv_at(item, 2)));

				sp_strv_push(ranked_ids, id);
			}

			sp_vec_push(lists, ranked_ids);
		}
	}

	order = static_cast<struct sp_strv*>(lists->len > 1 ? corpus_search_rrf(lists, 60) : lists->items[0]);

	for (i = 0; i < order->len && (int64_t)i < top_k * 2; i++) {
		sp_val *entry = static_cast<sp_val*>(sp_map_get(pool, order->items[i]));
		const char *doc = spv_str_or(spv_at(entry, 0), "");
		sp_val *meta = spv_at(entry, 1);
		int64_t len = (int64_t)sp_cplen(doc);

		if (total + len > CORPUS_SEARCH_MAX_CONTEXT_CHARS)
			continue;

		total += len;

		if (!spv_has(meta, "filepath"))
			return static_cast<struct sp_set*>(sp_raise(&KeyError, "'filepath'"));

		sp_set_add(seen, spv_to_str(spv_get(meta, "filepath")));
	}

	return seen;
}

/**
 * @brief Reads a JSON file.
 *
 * @param path  The file.
 * @return The value; NULL with a pending error.
 * @exception OSError when it cannot be read.
 * @exception JSONDecodeError when it is not JSON.
 */

static sp_val *load_json(const char *path)
{
	char *text = sp_fs_read_text(path);
	sp_val *value;

	if (!text)
		return NULL;

	value = sp_json_loads(text);

	if (!value && !sp_err())
		value = spv_dict();

	return value;
}

/**
 * @brief Scores a candidate on the question set, dense then hybrid.
 *
 * @param model      A key of bench_embedders_models().
 * @param coll_name  Collection holding its embeddings.
 * @return {"dense": {...}, "hybrid": {...}}, each with the recall per
 *         question kind, "global" and "ms" per question; NULL with a pending
 *         error on failure.
 * @exception KeyError when the model is not a candidate.
 * @exception OSError when the question set cannot be read.
 * @exception JSONDecodeError when it is not JSON.
 */

sp_val *bench_embedders_score(const char *model, const char *coll_name)
{
	static const char *const modes[] = { "dense", "hybrid" };
	const struct bench_embedders_model *entry = candidate(model);
	struct vector_store_vectors *qvecs = NULL;
	struct vector_collection *col;
	struct vector_store *store;
	sp_val *qs, *out = spv_dict(), *e;
	size_t m;

	if (!entry)
		return NULL;

	qs = load_json(bench_embedders_questions());

	if (!qs)
		return NULL;

	store = open_store();
	col = store ? vector_store_get_collection(store, coll_name) : NULL;

	if (!col)
		return NULL;

	if (!sp_streq(model, EMBEDDING_DEFAULT)) {
		struct sp_strv *texts = sp_strv_new();

		SPV_LIST_FOREACH(qs, e)
			sp_strv_push(texts, spv_str_or(spv_get(e, "q"), ""));

		qvecs = embedding_endpoint_embed(texts, semantics(model, entry, entry->query_prefix),
						 false);

		if (!qvecs)
			return NULL;
	}

	for (m = 0; m < SP_ARRAY_LEN(modes); m++) {
		sp_val *per = spv_dict(), *result = spv_dict(), *hits, *item;
		const char *kind;
		int64_t all = 0, all_hit = 0;
		double t0 = sp_time_now();
		size_t i = 0;

		SPV_LIST_FOREACH(qs, e) {
			const float *qv = qvecs ? vector_store_vectors_at(qvecs, i) : NULL;
			struct sp_set *seen;
			bool hit = false;
			sp_val *f;

			seen = bench_embedders_retrieve(col, qv, qvecs ? qvecs->dim : 0,
							spv_str_or(spv_get(e, "q"), ""),
							sp_streq(modes[m], "hybrid"));

			if (!seen)
				return NULL;

			SPV_LIST_FOREACH(spv_get(e, "expect"), f) {
				if (spv_is_str(f) && sp_set_has(seen, spv_as_str(f)))
					hit = true;
			}

			spv_append(spv_setdefault(per, spv_to_str(spv_get(e, "kind")), spv_list()),
				   spv_bool(hit));
			i++;
		}

		SPV_DICT_FOREACH(per, kind, hits) {
			int64_t sum = 0;

			SPV_LIST_FOREACH(hits, item)
				sum += spv_truthy(item);

			all += (int64_t)spv_len(hits);
			all_hit += sum;
			spv_set_float(result, kind, (double)sum / (double)spv_len(hits));
		}

		if (!all || !spv_len(qs))
			return static_cast<sp_val*>(sp_raise(&ZeroDivisionError, "division by zero"));

		spv_set_float(result, "global", (double)all_hit / (double)all);
		spv_set_float(result, "ms", (sp_time_now() - t0) * 1000 / (double)spv_len(qs));
		spv_set(out, modes[m], result);
	}

	return out;
}

/**
 * @brief Writes a rate as a whole percentage, right-aligned.
 *
 * @param rate   The rate.
 * @param width  Characters of the field.
 * @return The field.
 */

static char *percent(double rate, int width)
{
	return sp_fmt("%*s", width, sp_fmt("%.0f%%", rate * 100));
}

/**
 * @brief Reads one mode's rate of a kind, 0 when the kind was not asked.
 *
 * @param d     The mode's result.
 * @param kind  Question kind.
 * @return The rate.
 */

static double rate_of(const sp_val *d, const char *kind)
{
	return spv_get_float(d, kind, 0);
}

/**
 * @brief Orders models by decreasing global recall in one mode.
 *
 * @param a    First model's results (sp_val * list [name, result]).
 * @param b    Second one.
 * @param ctx  The mode, a string.
 * @return Negative when a recalls more.
 */

static int compare_global(const void *a, const void *b, void *ctx)
{
	double x = spv_get_float(spv_get(spv_at(static_cast<const sp_val*>(a), 1), static_cast<const char*>(ctx)), "global", 0);
	double y = spv_get_float(spv_get(spv_at(static_cast<const sp_val*>(b), 1), static_cast<const char*>(ctx)), "global", 0);

	return (x < y) - (x > y);
}

/**
 * @brief Prints the summary tables of the accumulated results.
 *
 * One table per mode, best global recall first. Says so when there is no
 * result file yet.
 *
 * @return 0; -1 with a pending error when the result file cannot be read.
 */

int bench_embedders_report(void)
{
	static const char *const modes[] = { "dense", "hybrid" };
	sp_val *res, *r;
	const char *name;
	size_t m, i;

	if (!sp_fs_is_file(bench_embedders_results())) {
		printf("no results yet — run a model first\n");

		return 0;
	}

	res = load_json(bench_embedders_results());

	if (!res)
		return -1;

	for (m = 0; m < SP_ARRAY_LEN(modes); m++) {
		sp_val *sorted = spv_list();
		char *upper = sp_upper(modes[m]);

		printf("\n=== %s ===\n", upper);
		printf("%-38s%7s%7s%7s%9s%7s\n", "model", "prose", "ident", "path", "GLOBAL", "ms");
		printf("%s\n", sp_repeat("-", 75));

		SPV_DICT_FOREACH(res, name, r)
			spv_append(sorted, spv_list_of(2, spv_str(name), r));

		spv_sort(sorted, compare_global, (void *)modes[m]);

		for (i = 0; i < spv_len(sorted); i++) {
			sp_val *item = spv_at(sorted, (int64_t)i);
			sp_val *d = spv_get(spv_at(item, 1), modes[m]);
			const char *model = spv_as_str(spv_at(item, 0));
			size_t len = sp_cplen(model);

			printf("%s%s%s %s %s %s %6.0f\n", model,
			       len < 38 ? sp_repeat(" ", 38 - len) : "", percent(rate_of(d, "prose"), 6),
			       percent(rate_of(d, "identifier"), 6), percent(rate_of(d, "path"), 6),
			       percent(spv_get_float(d, "global", 0), 8), spv_get_float(d, "ms", 0));
		}
	}

	return 0;
}

/**
 * @brief Builds or replays one candidate, records it and prints its scores.
 *
 * @param model    A candidate.
 * @param rescore  Whether to reuse the collection built before.
 * @return 0; -1 with a pending error on failure.
 */

static int bench_one(const char *model, bool rescore)
{
	static const char *const modes[] = { "dense", "hybrid" };
	const char *coll;
	double build_s = 0;
	sp_val *r, *res;
	size_t m;

	printf("[%s]\n", model);

	if (rescore) {
		coll = sp_streq(model, EMBEDDING_DEFAULT)
			       ? bench_embedders_source()
			       : sp_fmt("bench_%s", bench_embedders_tag(model));

		if (sp_fs_is_file(bench_embedders_results())) {
			sp_val *previous = load_json(bench_embedders_results());

			if (!previous)
				return -1;

			build_s = spv_as_float(spv_get(spv_get(previous, model), "build_s"), 0);
		}
	} else {
		coll = bench_embedders_build(model, &build_s);

		if (!coll)
			return -1;
	}

	r = bench_embedders_score(model, coll);

	if (!r)
		return -1;

	spv_set_int(r, "build_s", (int64_t)rint(build_s));
	res = sp_fs_is_file(bench_embedders_results()) ? load_json(bench_embedders_results())
						       : spv_dict();

	if (!res)
		return -1;

	spv_set(res, model, r);

	if (sp_fs_write_text(bench_embedders_results(), sp_json_dumps_ex(res, 0, 1)) < 0)
		return -1;

	for (m = 0; m < SP_ARRAY_LEN(modes); m++) {
		sp_val *d = spv_get(r, modes[m]);

		printf("  %-7s prose %.0f%%  ident %.0f%%  path %.0f%%  -> GLOBAL %.0f%%\n",
		       modes[m], rate_of(d, "prose") * 100, rate_of(d, "identifier") * 100,
		       rate_of(d, "path") * 100, spv_get_float(d, "global", 0) * 100);
	}

	return 0;
}

/**
 * @brief Entry point of the bake-off.
 *
 * Without argument or with --list, prints the candidates; --report prints
 * the summary tables; MODEL builds and scores one candidate and records it;
 * with --rescore, replays the questions without embedding the chunks again.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 1 when the model is unknown or the question set or
 *         collection is not named.
 */

int bench_embedders_main(int argc, char **argv)
{
	struct sp_strv *args = sp_strv_from_argv(argc - 1, argv + 1);
	struct sp_strv *names = sp_map_keys(bench_embedders_models());
	struct sp_strv *rest = sp_strv_new();
	const char *model;
	bool rescore;
	int status;
	size_t i;

	/* A model loaded from the hub by a helper must not use the xet transfer. */

	sp_env_setdefault("HF_HUB_DISABLE_XET", "1");

	if (!args->len || sp_streq(args->items[0], "--list")) {
		printf("models:");

		for (i = 0; i < names->len; i++)
			printf("\n  %s", names->items[i]);

		printf("\n");

		return 0;
	}

	if (sp_streq(args->items[0], "--report")) {
		status = bench_embedders_report();
	} else {
		/* --rescore replays the questions without encoding the chunks again. */

		rescore = sp_strv_contains(args, "--rescore");

		for (i = 0; i < args->len; i++) {
			if (!sp_startswith(args->items[i], "--"))
				sp_strv_push(rest, args->items[i]);
		}

		if (!rest->len) {
			fprintf(stderr, "%s\n", "IndexError: list index out of range");

			return 1;
		}

		model = rest->items[0];

		if (sp_streq(model, EMBEDDING_DEFAULT_ALIAS))
			model = EMBEDDING_DEFAULT;

		if (!sp_map_has(bench_embedders_models(), model)) {
			fprintf(stderr, "unknown: %s (see --list)\n", model);

			return 1;
		}

		if (sp_empty(bench_embedders_source()) || sp_empty(bench_embedders_questions())) {
			fprintf(stderr, "bench_embedders: set SPEAR_EVAL_COLLECTION and "
					"SPEAR_EVAL_QUESTIONS\n");

			return 1;
		}

		status = bench_one(model, rescore);
	}

	fflush(stdout);

	if (status < 0) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}
