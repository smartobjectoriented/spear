/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Retrieval over the session's corpora, the history archive, reindexing.
 */

#include <client/cli/corpus_search.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/session_workspace.h>
#include <client/cli/terminal_ui.h>
#include <client/context/workspace_context.h>
#include <client/retrieval/embedding.h>
#include <client/retrieval/index_corpus.h>
#include <client/retrieval/index_dir.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_app.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>

Vec *corpus_search_collection;

static Map *auto_corpus_by_collection;

static bool archive_warning;

/*
 * MiniLM's cosine distance does not discriminate identifiers, while the
 * store's substring filter cuts clean. Both rankings are fused with
 * Reciprocal Rank Fusion, which needs no comparable scores.
 */

static const char IDENT_RX[] = "[A-Za-z_][A-Za-z0-9_.-]*[A-Za-z0-9_]";

static const char FILENAME_RX[] = "[A-Za-z0-9_.-]+\\.[A-Za-z0-9_]{1,8}";

/**
 * @brief Maps a collection name to the corpus name, for the corpora an umbrella discovered.
 *
 * Only these are selected per question; a declared federation and a shared
 * corpus are attached every turn. Rebuilt by corpus_search_federated_corpora().
 *
 * @return The live map, collection name -> corpus name (const char *).
 */

Map *corpus_search_auto_corpus_by_collection(void)
{
	if (!auto_corpus_by_collection)
		auto_corpus_by_collection = Map::create();

	return auto_corpus_by_collection;
}

/**
 * @brief Pairs a collection with its path prefix.
 *
 * @param collection  The corpus's index.
 * @param prefix      Its path prefix; NULL reads as "".
 * @return The pair.
 */

CorpusSearchCorpus *CorpusSearchCorpus::create(VectorCollection *collection,
							const char *prefix)
{
	CorpusSearchCorpus *corpus = SP_NEW(CorpusSearchCorpus);

	corpus->collection = collection;
	corpus->prefix = prefix ? prefix : "";

	return corpus;
}

/**
 * @brief Wraps one collection as a retrieval set of its own, with an empty prefix.
 *
 * @param collection  The index to search.
 * @return A one-element list (CorpusSearchCorpus *).
 */

Vec *corpus_search_single(VectorCollection *collection)
{
	Vec *corpora = Vec::create();

	corpora->push(CorpusSearchCorpus::create(collection, ""));

	return corpora;
}

/**
 * @brief Names the collection a registered corpus is indexed into.
 *
 * An explicit "collection" wins. Otherwise the name is "adhoc_" followed by
 * the first eight hex digits of the MD5 of the tree's resolved path.
 *
 * @param spec  The corpus entry.
 * @return The collection name; NULL with a pending error on failure.
 * @exception KeyError when the spec names no collection and has no "path".
 */

const char *corpus_search_collection_name_for(const sp_val *spec)
{
	sp_val *explicit_name = spv_get(spec, "collection");
	const char *path;

	if (spv_truthy(explicit_name))
		return spv_to_str(explicit_name);

	if (!spv_has(spec, "path")) {
		sp_raise(&KeyError, "'path'");

		return NULL;
	}

	path = sp_path_realpath(spv_str_or(spv_get(spec, "path"), ""));

	return sp_cat("adhoc_", sp_slice(sp_md5_hex(path), 0, 8), NULL);
}

/**
 * @brief Tells how a chunk of a corpus must be addressed from the current tree.
 *
 * @param path  Root of the corpus.
 * @return "" for the tools' own directory, a relative path for a corpus below
 *         it, the absolute path otherwise.
 */

char *CorpusSearchCorpus::get_prefix(const char *path)
{
	char *corpus = sp_path_realpath(path);
	char *root = sp_path_realpath(session_workspace_project_root());

	if (sp_streq(corpus, root))
		return sp_strdup("");

	if (sp_startswith(corpus, sp_cat(root, "/", NULL)))
		return sp_path_relpath(corpus, root);

	return corpus;
}

/**
 * @brief Collects the values of a repeated `--flag value` option of the command line.
 *
 * Both `--flag value` and `--flag=value` count.
 *
 * @param flag  The option, dashes included.
 * @return Its values, in order.
 */

static Strv *cli_values(const char *flag)
{
	Strv *argv = chat_settings_argv();
	Strv *out = Strv::create();
	const char *with_eq = sp_cat(flag, "=", NULL);
	size_t i;

	for (i = 0; i < argv->len; i++) {
		const char *a = argv->items[i];

		if (sp_streq(a, flag) && i + 1 < argv->len)
			out->push(argv->items[i + 1]);
		else if (sp_startswith(a, with_eq))
			out->push(sp_split_n(a, "=", 1)->items[1]);
	}

	return out;
}

/**
 * @brief Lists every corpus a session retrieves from besides its own.
 *
 * Three sources, in this order: the spec's "corpora"; every registered corpus
 * marked "shared" or shared with one of the spec's families; `--with <name>`
 * on the command line. `--without <name>` removes any of them.
 *
 * @param spec      The session's corpus entry.
 * @param projects  The projects, {name: spec}.
 * @return The corpus names, in order, without duplicates.
 */

Strv *corpus_search_attached_corpus_names(const sp_val *spec, const sp_val *projects)
{
	Strv *names = Strv::create();
	Strv *families, *with, *kept;
	Set *dropped;
	const char *name;
	sp_val *item, *sub;
	size_t i;

	SPV_LIST_FOREACH(spv_get(spec, "corpora"), item)
		names->push(spv_to_str(item));

	families = WorkspaceContext::get_project_families(spec, NULL);

	SPV_DICT_FOREACH(projects, name, sub) {
		Strv *shared;
		bool common = false;

		if (names->contains(name))
			continue;

		if (!spv_truthy(spv_get(sub, "shared"))) {
			shared = WorkspaceContext::get_project_families(
				spv_dict_of("families", spv_get(sub, "shared_families"), NULL), NULL);

			for (i = 0; i < shared->len && !common; i++)
				common = families->contains(shared->items[i]);

			if (!common)
				continue;
		}

		names->push(name);
	}

	with = cli_values("--with");
	for (i = 0; i < with->len; i++)
		if (!names->contains(with->items[i]))
			names->push(with->items[i]);

	dropped = Set::from_strv(cli_values("--without"));
	kept = Strv::create();
	for (i = 0; i < names->len; i++)
		if (!Set::has(dropped, names->items[i]))
			kept->push(names->items[i]);

	return kept;
}

/**
 * @brief Gives the registry entry of the session's corpus.
 *
 * @param projects  The projects, {name: spec}.
 * @return The entry, the spec the session was launched with, or an empty dict.
 */

static sp_val *session_spec(const sp_val *projects)
{
	sp_val *spec = spv_get(projects, session_workspace_project());

	if (!spv_truthy(spec))
		spec = session_workspace_project_spec();

	return spv_truthy(spec) ? spec : spv_dict();
}

/**
 * @brief Opens the corpora attached to this session.
 *
 * A corpus that is not registered or has no index is reported on the standard
 * output and skipped. The session's own corpus is left to the caller.
 *
 * @return The attached corpora (CorpusSearchCorpus *), possibly
 *         none; NULL with a pending error on failure.
 * @exception Exception when the vector store cannot be opened.
 */

Vec *corpus_search_federated_corpora(void)
{
	Vec *out = Vec::create();
	LayeredIndex *client;
	Strv *names;
	Map *by_collection;
	sp_val *projects, *spec, *auto_names;
	const char *own;
	size_t i;

	projects = corpus_registry_load_projects();
	if (!projects)
		return NULL;

	spec = session_spec(projects);
	names = corpus_search_attached_corpus_names(spec, projects);

	if (!names->len)
		return out;

	client = corpus_search_db();
	if (!client)
		return NULL;

	auto_names = spv_get(spec, "auto_corpora");
	by_collection = corpus_search_auto_corpus_by_collection();
	by_collection->clear();

	/*
	 * The session's own corpus is CORPUS_ROOT, not the cwd: compared against
	 * the cwd, a session standing outside its own tree attached its own
	 * index a second time.
	 */

	own = sp_path_realpath(session_workspace_corpus_root());

	for (i = 0; i < names->len; i++) {
		const char *n = names->items[i];
		sp_val *sub = spv_get(projects, n);
		VectorCollection *col;
		const char *path, *collection;

		if (!spv_truthy(sub)) {
			sp_print("%scorpus '%s' is not registered — skipped%s", TERMINAL_UI_C_WARN, n,
				 TERMINAL_UI_C_RST);
			continue;
		}

		path = spv_str_or(spv_get(sub, "path"), "");

		if (sp_streq(sp_path_realpath(path), own))
			continue;

		collection = corpus_search_collection_name_for(sub);
		col = collection ? client->get_collection(collection) : NULL;

		if (!col) {
			const char *how;

			if (!sp_err_is(&Exception))
				return NULL;

			sp_err_clear();

			/* An image has no spear-index: a tree is indexed from a session. */

			how = sp_empty(chat_settings_shipped_db_path())
				      ? sp_fmt("spear-index %s", path)
				      : sp_fmt("open a session in %s and run /reindex", path);
			collection = corpus_search_collection_name_for(sub);
			if (!collection)
				return NULL;

			sp_print("%scorpus '%s' has no index yet (%s) — index it with: %s%s",
				 TERMINAL_UI_C_WARN, n, collection, how, TERMINAL_UI_C_RST);
			continue;
		}

		out->push(CorpusSearchCorpus::create(col, CorpusSearchCorpus::get_prefix(path)));

		if (spv_contains_str(auto_names, n))
			by_collection->set(col->get_name(), (void *)n);
	}

	return out;
}

/**
 * @brief Opens the session's retrieval set: its own corpus plus whatever is attached.
 *
 * A corpus declaring "autoindex" has its missing index built first; any other
 * gets a line saying that indexing is optional.
 *
 * @return The corpora (CorpusSearchCorpus *), own first; NULL when
 *         the session has no retrieval. NULL is also the failure value: test
 *         sp_err().
 * @exception Exception when the vector store cannot be opened, or when the
 *            index is still missing after it was built.
 */

Vec *corpus_search_init_store(void)
{
	Vec *attached, *corpora;
	LayeredIndex *client;
	VectorCollection *col;
	const char *name = session_workspace_collection_name();
	char *prefix;
	size_t i;

	attached = corpus_search_federated_corpora();
	if (!attached)
		return NULL;

	client = corpus_search_db();
	if (!client)
		return NULL;

	corpora = Vec::create();

	/*
	 * After /cd the corpus sits below the directory the tools run in, and
	 * its chunks are addressed from there like a federated one's.
	 */

	prefix = CorpusSearchCorpus::get_prefix(session_workspace_corpus_root());
	col = client->get_collection(name);

	if (col) {
		corpora->push(CorpusSearchCorpus::create(col, sp_path_isabs(prefix) ? "" : prefix));
	} else {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();

		if (CorpusSearchCorpus::autoindexes()) {
			Strv *argv;

			/* This corpus declares that a missing index is built on sight. */

			sp_print("%sCorpus %s missing — indexing %s...%s", TERMINAL_UI_C_WARN, name,
				 session_workspace_corpus_root(), TERMINAL_UI_C_RST);
			argv = corpus_search_reindex_command();
			if (!argv || !sp_proc_run(argv, NULL))
				return NULL;

			col = client->get_collection(name);
			if (!col)
				return NULL;

			corpora->push(CorpusSearchCorpus::create(col, ""));
		} else {
			/*
			 * Indexing a generic tree is opt-in. Said even when other
			 * corpora are attached: the banner sums them under this
			 * project's name.
			 */

			sp_print("%sNo index for this corpus yet — use /reindex to build one "
				 "(optional).%s", TERMINAL_UI_C_DIM, TERMINAL_UI_C_RST);

			if (!attached->len)
				sp_print("%sThis session has no retrieval. To use an indexed corpus, "
					 "/cd into its tree, or attach one with --with <name> "
					 "(/corpus lists them).%s", TERMINAL_UI_C_WARN,
					 TERMINAL_UI_C_RST);

			if (!attached->len)
				return NULL;
		}
	}

	corpora->extend(attached);

	if (attached->len) {
		int64_t total = 0;

		for (i = 0; i < corpora->len; i++) {
			CorpusSearchCorpus *c = static_cast<CorpusSearchCorpus*>(corpora->items[i]);
			int64_t count = VectorCollection::count(c->collection);

			if (count < 0)
				return NULL;

			total += count;
		}

		sp_print("%sretrieving from %zu corpora (%lld chunks)%s", TERMINAL_UI_C_DIM,
			 corpora->len, (long long)total, TERMINAL_UI_C_RST);
	}

	return corpora->len ? corpora : NULL;
}

/**
 * @brief Orders strings by decreasing length in code points.
 *
 * @param a    First string.
 * @param b    Second string.
 * @param ctx  Unused.
 * @return Negative when a is longer, positive when b is, zero otherwise.
 */

static int longer_first(const void *a, const void *b, void *ctx)
{
	size_t la = sp_cplen(static_cast<const char*>(a)), lb = sp_cplen(static_cast<const char*>(b));

	return (la < lb) - (la > lb);
}

/**
 * @brief Sorts strings by decreasing length, equal lengths keeping their order.
 *
 * @param items  The strings.
 * @return A sorted copy.
 */

static Strv *by_length_desc(const Strv *items)
{
	Vec *v = Vec::create();
	Strv *out = Strv::create();
	size_t i;

	for (i = 0; i < items->len; i++)
		v->push((void *)items->items[i]);

	v->sort(longer_first, NULL);

	for (i = 0; i < v->len; i++)
		out->push(static_cast<const char*>(v->items[i]));

	return out;
}

/**
 * @brief Extracts the query tokens that deserve an exact search.
 *
 * Kept: tokens of four characters or more that hold an underscore, a dot, a
 * capital after the first character, or only capitals. Longest first.
 *
 * @param query      The question.
 * @param max_terms  Terms returned at most (CORPUS_SEARCH_LEX_MAX_TERMS by default).
 * @return The terms, without duplicates.
 */

Strv *corpus_search_ident_terms(const char *query, int64_t max_terms)
{
	Strv *found = Re::findall_p(IDENT_RX, 0, query);
	Strv *terms = Strv::create();
	Strv *sorted;
	size_t i;

	for (i = 0; i < found->len; i++) {
		const char *t = found->items[i];
		bool inner_capital = false;
		const char *c;

		if (sp_cplen(t) < 4)
			continue;

		/*
		 * A leading capital alone is not enough: ordinary words at the
		 * start of a sentence carry one too.
		 */

		for (c = t + 1; *c; c++)
			if (*c >= 'A' && *c <= 'Z')
				inner_capital = true;

		if (strchr(t, '_') || strchr(t, '.') || sp_isupper(t) || inner_capital)
			terms->push(t);
	}

	/* longest first: those are the most specific */

	sorted = by_length_desc(Strv::unique(terms));

	return Strv::slice(sorted, 0, max_terms);
}

/**
 * @brief Counts the lines that define a term rather than use it.
 *
 * The term at line start (an assignment, a label), `#define term` (a macro),
 * or `term(` on a line not ending with `;` (a function header, as opposed to
 * a declaration or a call).
 *
 * @param body  Text of the chunk without its header.
 * @param term  The term.
 * @return The number of defining lines.
 */

static int64_t definition_lines(const char *body, const char *term)
{
	Strv *lines = sp_split(body, "\n");
	const char *define = sp_cat("#define ", term, NULL);
	const char *call = sp_cat(term, "(", NULL);
	int64_t n = 0;
	size_t i;

	for (i = 0; i < lines->len; i++) {
		const char *s = sp_lstrip(lines->items[i]);

		if (sp_startswith(s, term) || sp_startswith(s, define) ||
		    (sp_contains(s, call) && !sp_endswith(sp_rstrip(s), ";")))
			n++;
	}

	return n;
}

/**
 * @brief Scores a lexical hit, so that hits of one term can be ranked.
 *
 * The path weighs most: the term being the file's name, then appearing in the
 * path. Then the body: a line that defines the term counts three times a
 * plain occurrence.
 *
 * @param doc   Text of the chunk, header included.
 * @param meta  Metadata of the chunk; "filepath" is read.
 * @param term  The term searched.
 * @return The score.
 */

int64_t corpus_search_definition_score(const char *doc, const sp_val *meta, const char *term)
{
	const char *path = spv_str_or(spv_get(meta, "filepath"), "");
	Strv *parts;
	const char *body;
	int64_t score = 0;

	if (sp_streq(term, sp_path_basename(path)))
		score += 100;
	else if (sp_contains(path, term))
		score += 50;

	parts = sp_split_n(doc, "\n\n", 1);
	body = parts->items[parts->len - 1];

	return score + 3 * definition_lines(body, term) + (int64_t)sp_count(body, term);
}

/**
 * @brief An id with its fused score.
 */

struct fused {
	const char *id; /**< Document id. */
	double score;   /**< Sum of 1 / (k + rank) over the rankings. */
};

/**
 * @brief Orders fused ids by decreasing score.
 *
 * @param a    First struct fused.
 * @param b    Second struct fused.
 * @param ctx  Unused.
 * @return Negative when a scores higher, positive when b does, zero on a tie.
 */

static int fused_cmp(const void *a, const void *b, void *ctx)
{
	const struct fused *x = static_cast<const struct fused*>(a), *y = static_cast<const struct fused*>(b);

	return (x->score < y->score) - (x->score > y->score);
}

/**
 * @brief Merges rankings by Reciprocal Rank Fusion.
 *
 * @param ranked_lists  The rankings, best first (Strv * of ids).
 * @param k             Constant that flattens the weight of the list heads
 *                      (60 by default).
 * @return Every id, by decreasing fused score; ties keep first-seen order.
 */

Strv *corpus_search_rrf(const Vec *ranked_lists, int64_t k)
{
	Map *index = Map::create();
	Vec *order = Vec::create();
	Strv *out = Strv::create();
	size_t i, rank;

	for (i = 0; i < ranked_lists->len; i++) {
		const Strv *lst = static_cast<const Strv*>(ranked_lists->items[i]);

		for (rank = 0; rank < lst->len; rank++) {
			struct fused *f = static_cast<struct fused*>(index->get(lst->items[rank]));

			if (!f) {
				f = SP_NEW(struct fused);
				f->id = lst->items[rank];
				f->score = 0.0;
				index->set(f->id, f);
				order->push(f);
			}

			f->score = f->score + 1.0 / (double)(k + (int64_t)rank + 1);
		}
	}

	order->sort(fused_cmp, NULL);

	for (i = 0; i < order->len; i++)
		out->push(((struct fused *)order->items[i])->id);

	return out;
}

/**
 * @brief One lexical candidate: a chunk with its metadata.
 */

struct candidate {
	const char *id;     /**< Chunk id. */
	const char *doc;    /**< Its text. */
	const sp_val *meta; /**< Its metadata. */
	int64_t score;      /**< Definition score for the current term. */
};

/**
 * @brief Gives the lexical candidates of one needle.
 *
 * The lexical channel is a bonus, never a point of failure: an error of the
 * store reads as no candidate.
 *
 * @param collection  The index.
 * @param needle      Substring searched in the chunks.
 * @return The candidates (struct candidate *); NULL when the needle is
 *         absent or too common to discriminate.
 */

static Vec *lex_get(VectorCollection *collection, const char *needle)
{
	struct vector_store_get_opts opts = {
		.where_document = spv_dict_of("$contains", spv_str(needle), NULL),
		.limit = CORPUS_SEARCH_LEX_SATURATION,
		.include = VECTOR_STORE_INCLUDE_DOCUMENTS | VECTOR_STORE_INCLUDE_METADATAS,
	};
	Strv *ids, *docs;
	Vec *out;
	sp_val *hit, *metas;
	size_t i;

	hit = VectorCollection::get(collection, &opts);

	if (!hit) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();

		return NULL;
	}

	ids = VectorStore::result_strings(spv_get(hit, "ids"));

	if (!ids->len || ids->len >= CORPUS_SEARCH_LEX_SATURATION)
		return NULL;

	docs = VectorStore::result_strings(spv_get(hit, "documents"));
	metas = spv_get(hit, "metadatas");
	out = Vec::create();

	for (i = 0; i < ids->len && i < docs->len && i < spv_len(metas); i++) {
		struct candidate *c = SP_NEW(struct candidate);

		c->id = ids->items[i];
		c->doc = docs->items[i];
		c->meta = spv_at(metas, (int64_t)i);
		out->push(c);
	}

	return out;
}

/**
 * @brief Gives the hits of a query term, anchored on a path separator when it names a file.
 *
 * A substring filter finds "ls.c" inside "syscalls.c" too; searching "/ls.c"
 * first restores the file-name meaning.
 *
 * @param collection  The index.
 * @param term        The term.
 * @return The candidates (struct candidate *), or NULL.
 */

static Vec *lex_candidates(VectorCollection *collection, const char *term)
{
	if (Re::fullmatch_p(FILENAME_RX, 0, term)) {
		Vec *anchored = lex_get(collection, sp_cat("/", term, NULL));

		if (anchored && anchored->len)
			return anchored;
	}

	return lex_get(collection, term);
}

/**
 * @brief Orders lexical candidates by decreasing definition score.
 *
 * @param a    First struct candidate.
 * @param b    Second struct candidate.
 * @param ctx  Unused.
 * @return Negative when a scores higher, positive when b does, zero on a tie.
 */

static int candidate_cmp(const void *a, const void *b, void *ctx)
{
	const struct candidate *x = static_cast<const struct candidate*>(a), *y = static_cast<const struct candidate*>(b);

	return (x->score < y->score) - (x->score > y->score);
}

/**
 * @brief A retrieved chunk.
 */

struct chunk {
	const char *doc;    /**< Its text. */
	const sp_val *meta; /**< Its metadata. */
	const char *prefix; /**< Path prefix of its corpus. */
};

/**
 * @brief Gathers the dense and lexical candidates of one collection.
 *
 * The query is embedded with the model the collection's metadata names, so a
 * collection indexed with another model stays queryable.
 *
 * @param collection  The index.
 * @param query       The question.
 * @param top_k       Breadth of the search.
 * @param pool        Receives the chunks by id (struct chunk *, prefix unset).
 * @param lists       Receives the rankings to fuse (Strv * of ids).
 * @return 0; -1 with a pending error on failure.
 */

static int retrieve_one(VectorCollection *collection, const char *query, int64_t top_k,
			Map **pool, Vec **lists)
{
	struct vector_store_query_opts opts = {
		.n_results = top_k * 2,
		.include = VECTOR_STORE_INCLUDE_DOCUMENTS | VECTOR_STORE_INCLUDE_METADATAS |
			   VECTOR_STORE_INCLUDE_DISTANCES,
	};
	Strv *ids, *docs, *terms;
	sp_val *dense, *metas;
	float *qvec;
	size_t dim = 0, i, j;

	qvec = embedding_embed_query(query, embedding_collection_model(collection), &dim);

	if (!qvec) {
		if (sp_err())
			return -1;

		opts.query_texts = Strv::of(query, NULL);
	} else {
		opts.query_embeddings = qvec;
		opts.n_queries = 1;
		opts.dim = dim;
	}

	dense = VectorCollection::query(collection, &opts);
	if (!dense)
		return -1;

	ids = VectorStore::result_strings(spv_at(spv_get(dense, "ids"), 0));
	docs = VectorStore::result_strings(spv_at(spv_get(dense, "documents"), 0));
	metas = spv_at(spv_get(dense, "metadatas"), 0);

	*pool = Map::create();
	*lists = Vec::create();

	for (i = 0; i < ids->len && i < docs->len && i < spv_len(metas); i++) {
		struct chunk *c = SP_NEW(struct chunk);

		c->doc = docs->items[i];
		c->meta = spv_at(metas, (int64_t)i);
		(*pool)->set(ids->items[i], c);
	}

	(*lists)->push(ids->copy());

	terms = corpus_search_ident_terms(query, CORPUS_SEARCH_LEX_MAX_TERMS);

	for (j = 0; j < terms->len; j++) {
		Vec *candidates = lex_candidates(collection, terms->items[j]);
		Strv *ranked;

		if (sp_err())
			return -1;

		if (!candidates || !candidates->len)
			continue;

		for (i = 0; i < candidates->len; i++) {
			struct candidate *c = static_cast<struct candidate*>(candidates->items[i]);

			c->score = corpus_search_definition_score(sp_or(c->doc, ""), c->meta,
								  terms->items[j]);
		}

		candidates->sort(candidate_cmp, NULL);

		ranked = Strv::create();

		for (i = 0; i < candidates->len && i < CORPUS_SEARCH_LEX_PER_TERM; i++) {
			struct candidate *c = static_cast<struct candidate*>(candidates->items[i]);

			if (!(*pool)->has(c->id)) {
				struct chunk *chunk = SP_NEW(struct chunk);

				chunk->doc = c->doc;
				chunk->meta = c->meta;
				(*pool)->set(c->id, chunk);
			}

			ranked->push(c->id);
		}

		(*lists)->push(ranked);
	}

	return 0;
}

/**
 * @brief Queries the session's index for the model, in the middle of a turn.
 *
 * Never fails: an unindexed project and a failed search are answered with a
 * line starting with "ERROR:".
 *
 * @param query  What to look for.
 * @param top_k  Breadth of the search (CORPUS_SEARCH_SEARCH_CORPUS_TOP_K by default).
 * @return The matching chunks, cut at CORPUS_SEARCH_SEARCH_CORPUS_MAX_CHARS
 *         characters, or a one-line message.
 */

char *corpus_search_search_corpus(const char *query, int64_t top_k)
{
	char *context;

	if (!corpus_search_collection)
		return sp_strdup("ERROR: no corpus is indexed for this project");

	context = corpus_search_retrieve_context(corpus_search_collection, query, top_k, NULL);

	if (!context) {
		char *msg = sp_fmt("ERROR: corpus search failed: %s", sp_err_msg());

		sp_err_clear();

		return msg;
	}

	if (!*sp_strip(context))
		return sp_strdup("(no match in the indexed corpora)");

	if (sp_cplen(context) > CORPUS_SEARCH_SEARCH_CORPUS_MAX_CHARS)
		context = sp_cat(sp_cpslice(context, 0, CORPUS_SEARCH_SEARCH_CORPUS_MAX_CHARS),
				 "\n… (truncated; ask a narrower query)", NULL);

	return context;
}

/**
 * @brief Rewrites a chunk's `# File:` header relative to the federation root.
 *
 * Chunks are indexed relative to their own corpus, but the tools run at the
 * federation root.
 *
 * @param doc     Text of the chunk.
 * @param meta    Its metadata; "filepath" is read.
 * @param prefix  Path prefix of its corpus.
 * @param rooted  Receives the chunk's path as the tools see it.
 * @return The chunk, header rewritten.
 */

static const char *reroot(const char *doc, const sp_val *meta, const char *prefix,
			  const char **rooted)
{
	const char *fp = spv_str_or(spv_get(meta, "filepath"), "");
	char *head, *rest;

	if (sp_empty(prefix)) {
		*rooted = fp;

		return doc;
	}

	*rooted = *fp ? sp_path_join(prefix, fp, NULL) : fp;

	if (sp_partition(doc, "\n\n", &head, &rest) && sp_startswith(head, "# File: ") && *fp)
		doc = sp_cat(sp_replace_n(head, fp, *rooted, 1), "\n\n", rest, NULL);

	return doc;
}

/**
 * @brief Tells whether a question names a corpus or the directory it lives in.
 *
 * Whole words, without regard to case; the basename of the path counts too.
 *
 * @param name   The corpus name.
 * @param path   Its root.
 * @param query  The question.
 * @return Whether either word occurs.
 */

static __attribute__((unused)) bool mentioned(const char *name, const char *path,
					      const char *query)
{
	const char *words[2] = { name, sp_path_basename(sp_rstrip_chars(path, "/")) };
	size_t i;

	for (i = 0; i < 2; i++) {
		if (i == 1 && sp_streq(words[1], words[0]))
			continue;

		if (!sp_empty(words[i]) &&
		    Re::search_p(sp_fmt("\\b%s\\b", Re::escape(words[i])), SP_RE_I, query))
			return true;
	}

	return false;
}

/**
 * @brief Narrows the discovered corpora to the ones a question names.
 *
 * Named corpora win; when the question names none, the part sharing the
 * workspace's own name is kept, else all of them. Corpora that were not
 * discovered by an umbrella are untouched.
 *
 * @param corpora   The retrieval set (CorpusSearchCorpus *).
 * @param query     The question.
 * @param projects  The projects, {name: spec}; NULL to read the registry.
 * @return The corpora to query, in the same order.
 */

Vec *corpus_search_select_corpora(const Vec *corpora, const char *query,
					    const sp_val *projects)
{
	Map *by_collection = corpus_search_auto_corpus_by_collection();
	Strv *values, *names, *keep;
	Set *named = Set::create();
	const char *project = session_workspace_project();
	const char *primary = NULL;
	Vec *out, *map_values;
	char *remaining;
	size_t i, j;

	if (!Map::get_len(by_collection) || sp_empty(query))
		return corpora->copy();

	if (!projects) {
		projects = corpus_registry_load_projects();
		if (!projects)
			return NULL;
	}

	if (sp_startswith(project, "workspace:"))
		primary = sp_split_n(project, ":", 1)->items[1];

	/*
	 * Longest name first, blanking what it matched: `-` is a word boundary,
	 * so `\bso3\b` would fire inside `lib-so3`.
	 */

	values = Strv::create();
	map_values = Map::values(by_collection);
	for (i = 0; i < map_values->len; i++)
		values->push(static_cast<const char*>(map_values->items[i]));

	values = Strv::unique(values);
	names = by_length_desc(values);
	remaining = sp_strdup(query);

	for (i = 0; i < names->len; i++) {
		const char *name = names->items[i];
		const char *path = spv_str_or(spv_get(spv_get(projects, name), "path"), "");
		Strv *words = Strv::of(name, NULL);

		if (!words->contains(sp_path_basename(sp_rstrip_chars(path, "/"))))
			words->push(sp_path_basename(sp_rstrip_chars(path, "/")));

		words = by_length_desc(words);

		for (j = 0; j < words->len; j++) {
			const char *pattern;

			if (sp_empty(words->items[j]))
				continue;

			/* A following `/` is fine: `so3/usr/src` names the corpus too. */

			pattern = sp_fmt("(?<![\\w-])%s(?![\\w-])", Re::escape(words->items[j]));

			if (Re::search_p(pattern, SP_RE_I, remaining)) {
				Set::add(named, name);
				remaining = Re::sub_p(pattern, SP_RE_I, " ", remaining, 0);

				break;
			}
		}
	}

	if (Set::len(named))
		keep = Set::items(named);
	else if (primary && values->contains(primary))
		keep = Strv::of(primary, NULL);
	else
		keep = values;

	out = Vec::create();

	for (i = 0; i < corpora->len; i++) {
		CorpusSearchCorpus *c = static_cast<CorpusSearchCorpus*>(corpora->items[i]);
		const char *auto_name = static_cast<const char*>(by_collection->get(
						   c->collection->get_name()));

		if (!auto_name || keep->contains(auto_name))
			out->push(c);
	}

	return out;
}

/**
 * @brief Retrieves from one corpus or several, fusing the rankings.
 *
 * Each corpus contributes its own best hits. A corpus whose search fails is
 * skipped. Chunk headers are rewritten relative to the directory the tools
 * run in. A chunk that would exceed CORPUS_SEARCH_MAX_CONTEXT_CHARS is left
 * out without stopping the ones after it.
 *
 * @param corpora  The retrieval set (CorpusSearchCorpus *); see
 *                 corpus_search_single() for a lone collection.
 * @param query    The question.
 * @param top_k    Breadth of the search (CORPUS_SEARCH_TOP_K by default); up
 *                 to twice as many chunks are returned.
 * @param seen     Receives the paths of the files retrieved. May be NULL.
 * @return The chunks joined by "\n\n---\n\n", "" when nothing matched; NULL
 *         with a pending error on failure.
 */

char *corpus_search_retrieve_context(const Vec *corpora, const char *query,
				     int64_t top_k, Set **seen)
{
	Map *pool = Map::create();
	Vec *lists = Vec::create();
	Strv *parts = Strv::create();
	Set *paths = Set::create();
	Strv *order;
	Vec *selected;
	size_t total = 0, i, j;

	selected = corpus_search_select_corpora(corpora, query, NULL);
	if (!selected)
		return NULL;

	for (i = 0; i < selected->len; i++) {
		CorpusSearchCorpus *c = static_cast<CorpusSearchCorpus*>(selected->items[i]);
		Map *sub_pool;
		Vec *sub_lists;
		Strv *keys;
		const char *name;

		if (retrieve_one(c->collection, query, top_k, &sub_pool, &sub_lists) < 0) {
			if (!sp_err_is(&Exception))
				return NULL;

			/* one broken corpus must not sink the whole turn */

			sp_err_clear();
			continue;
		}

		/*
		 * Ids are per corpus, so two corpora can collide on the same
		 * relative path: the key holds the corpus as well.
		 */

		name = c->collection->get_name();
		keys = Map::keys(sub_pool);

		for (j = 0; j < keys->len; j++) {
			struct chunk *src = static_cast<struct chunk*>(sub_pool->get(keys->items[j]));
			struct chunk *dst = SP_NEW(struct chunk);

			*dst = *src;
			dst->prefix = c->prefix;
			pool->set(sp_cat(name, "\n", keys->items[j], NULL), dst);
		}

		for (j = 0; j < sub_lists->len; j++) {
			const Strv *l = static_cast<const Strv*>(sub_lists->items[j]);
			Strv *keyed = Strv::create();
			size_t k;

			for (k = 0; k < l->len; k++)
				keyed->push(sp_cat(name, "\n", l->items[k], NULL));

			lists->push(keyed);
		}
	}

	if (lists->len > 1)
		order = corpus_search_rrf(lists, 60);
	else
		order = static_cast<Strv*>(lists->len ? lists->items[0] : Strv::create());

	for (i = 0; i < order->len && (int64_t)i < top_k * 2; i++) {
		struct chunk *c = static_cast<struct chunk*>(pool->get(order->items[i]));
		const char *rooted;
		const char *doc = reroot(sp_or(c->doc, ""), c->meta, c->prefix, &rooted);
		size_t len = sp_cplen(doc);

		/* `continue`, not `break`: one large chunk must not condemn the rest. */

		if (total + len > CORPUS_SEARCH_MAX_CONTEXT_CHARS)
			continue;

		parts->push(doc);
		total += len;
		Set::add(paths, rooted);
	}

	if (seen)
		*seen = paths;

	return sp_join("\n\n---\n\n", parts);
}

/**
 * @brief Opens the vector store: the personal index over the shipped ones.
 *
 * The project's and the image's shipped indexes are layered under the
 * personal one when they exist and are distinct from it.
 *
 * @return The layered index; NULL with a pending error on failure.
 * @exception Exception when a store cannot be opened.
 */

LayeredIndex *corpus_search_db(void)
{
	const char *candidates[2] = { chat_settings_project_db_path(),
				      chat_settings_shipped_db_path() };
	Vec *shipped = Vec::create();
	Set *seen = Set::create();
	VectorStore *own;
	size_t i;

	own = VectorStore::open(chat_settings_db_path());
	if (!own)
		return NULL;

	Set::add(seen, sp_path_realpath(chat_settings_db_path()));

	for (i = 0; i < 2; i++) {
		const char *path = candidates[i];
		const char *resolved;
		VectorStore *store;

		if (sp_empty(path) ||
		    !sp_fs_is_file(sp_path_join(path, VECTOR_STORE_CATALOG_FILE, NULL)))
			continue;

		resolved = sp_path_realpath(path);
		if (Set::has(seen, resolved))
			continue;

		store = VectorStore::open(path);
		if (!store)
			return NULL;

		shipped->push(store);
		Set::add(seen, resolved);
	}

	return LayeredIndex::create(own, shipped);
}

/**
 * @brief Layers a personal store over shipped ones.
 *
 * @param own      The personal store.
 * @param shipped  The shipped stores in priority order (VectorStore *);
 *                 NULL for none.
 * @return The layered index.
 */

LayeredIndex *LayeredIndex::create(VectorStore *own, const Vec *shipped)
{
	LayeredIndex *self = SP_NEW(LayeredIndex);

	self->own = own;
	self->shipped = shipped ? shipped->copy() : Vec::create();

	return self;
}

/**
 * @brief Opens a collection from the first store that has it.
 *
 * @param name  Collection name.
 * @return The collection; NULL with a pending error on failure.
 * @exception NotFoundError when no store has the collection.
 * @exception Exception when a store fails for another reason.
 */

VectorCollection *LayeredIndex::get_collection(const char *name)
{
	VectorStore *client = this->own;
	size_t i;

	for (i = 0; i < this->shipped->len; i++) {
		VectorCollection *col = VectorStore::get_collection(client, name);

		if (col)
			return col;

		if (!sp_err_is(&NotFoundError))
			return NULL;

		sp_err_clear();
		client = static_cast<VectorStore*>(this->shipped->items[i]);
	}

	return VectorStore::get_collection(client, name);
}

/**
 * @brief Lists the collections of every store, the first of a name winning.
 *
 * @return The collections (VectorCollection *); NULL with a pending
 *         error on failure.
 */

Vec *LayeredIndex::list_collections()
{
	Map *found = Map::create();
	Vec *out = Vec::create();
	size_t i, j;

	for (i = 0; i <= this->shipped->len; i++) {
		VectorStore *client = static_cast<VectorStore*>(i ? this->shipped->items[i - 1] : this->own);
		Vec *colls = VectorStore::list_collections(client);

		if (!colls)
			return NULL;

		for (j = 0; j < colls->len; j++) {
			const char *name = (static_cast<const VectorCollection*>(colls->items[j]))->get_name();

			if (found->has(name))
				continue;

			found->set(name, colls->items[j]);
			out->push(colls->items[j]);
		}
	}

	return out;
}

/**
 * @brief Runs one history-index operation in a worker process.
 *
 * A child failure must not be confused with an empty search or a successful
 * deletion, so every failure reads as no answer.
 *
 * @param action   "index", "forget" or "search".
 * @param payload  The operation's arguments, a dict merged into the request.
 * @return The worker's text result; NULL on any failure, without a pending
 *         error.
 */

static const char *archive_operation(const char *action, const sp_val *payload)
{
	struct sp_proc_opts opts = {
		.timeout = 45, .capture_output = true, .text = true };
	sp_val *request = spv_dict_of("db_path", spv_str(chat_settings_db_path()),
				      "action", spv_str(action), NULL);
	struct sp_proc_result *result;
	sp_val *answer, *value;

	spv_update(request, payload);
	opts.input = sp_json_dumps_ex(request, SP_JSON_UNICODE, -1);

	result = sp_proc_run(Strv::of(sp_app_program("spear-corpus"), "archive-worker", NULL), &opts);

	if (!result) {
		sp_err_clear();

		return NULL;
	}

	if (result->timed_out || result->returncode != 0)
		return NULL;

	answer = sp_json_loads(result->out);

	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	value = spv_get(answer, "result");

	return spv_is_str(value) ? spv_as_str(value) : NULL;
}

/**
 * @brief Indexes one history record for later search, in the worker process.
 *
 * Records shorter than 40 characters are not indexed. A failure is reported
 * once on the standard output; the JSONL archive stays authoritative.
 *
 * @param rec  The record: "ts", "role", "content".
 */

void corpus_search_archive_index(const sp_val *rec)
{
	const char *content = sp_cpslice(spv_str_or(spv_get(rec, "content"), ""), 0, 1500);
	sp_val *record;

	if (sp_cplen(content) < 40)
		return;

	record = spv_dict_of("ts", spv_has(rec, "ts") ? spv_get(rec, "ts") : spv_str(""),
			     "role", spv_has(rec, "role") ? spv_get(rec, "role") : spv_str(""),
			     "content", spv_str(content), NULL);

	if (!archive_operation("index", spv_dict_of("record", record, "project",
						    spv_str(session_workspace_project()), NULL))) {
		if (!archive_warning) {
			sp_print("%sHistory search index unavailable; JSONL archive retained.%s",
				 TERMINAL_UI_C_WARN, TERMINAL_UI_C_RST);
			archive_warning = true;
		}
	}
}

/**
 * @brief Removes the history-index entries whose text matches a pattern.
 *
 * @param pattern  Regular expression, matched without regard to case.
 * @return The worker's report, or a line saying that no deletion was confirmed.
 */

const char *corpus_search_archive_forget(const char *pattern)
{
	const char *result = archive_operation("forget",
					       spv_dict_of("pattern", spv_str(pattern), NULL));

	return result ? result : "(history index unavailable; no deletion confirmed)";
}

/**
 * @brief Searches the history index.
 *
 * @param query  What to look for.
 * @param n      Entries returned at most (5 by default).
 * @return The matching entries, or a line saying that the index is unavailable.
 */

const char *corpus_search_archive_search(const char *query, int64_t n)
{
	const char *result = archive_operation("search", spv_dict_of("query", spv_str(query),
								     "n", spv_int(n), NULL));

	return result ? result : "(history search index unavailable)";
}

/**
 * @brief Reads a declared property of the corpus this session opened.
 *
 * Read from the registry entry, falling back to the spec the session was
 * launched with: an ad hoc corpus has no registry entry.
 *
 * @param name  Key of the property.
 * @param dflt  Value when the corpus does not declare it; may be NULL.
 * @return The declared value, or `dflt`.
 */

sp_val *CorpusSearchCorpus::property(const char *name, sp_val *dflt)
{
	sp_val *projects = corpus_registry_load_projects();
	sp_val *spec;

	if (!projects) {
		sp_err_clear();
		projects = spv_dict();
	}

	spec = session_spec(projects);

	return spv_has(spec, name) ? spv_get(spec, name) : dflt;
}

/**
 * @brief Tells which indexer rebuilds this corpus.
 *
 * @return "buildsystem" for the curated walk, "generic" by default; NULL when
 *         the declared value is not a string.
 */

const char *CorpusSearchCorpus::indexer()
{
	sp_val *value = CorpusSearchCorpus::property("indexer", spv_str("generic"));

	return spv_is_str(value) ? spv_as_str(value) : NULL;
}

/**
 * @brief Tells whether a missing index is built on first sight.
 *
 * @return Whether the corpus declares "autoindex".
 */

bool CorpusSearchCorpus::autoindexes()
{
	return spv_truthy(CorpusSearchCorpus::property("autoindex", spv_bool(false)));
}

/**
 * @brief Converts a declared count to an integer as int() would.
 *
 * @param v    The declared value.
 * @param out  Receives the integer.
 * @return 0; -1 with a pending error when the value is no number.
 * @exception ValueError when a string does not hold an integer.
 * @exception TypeError for a list, a dict or None.
 */

static int to_int(const sp_val *v, int64_t *out)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
		*out = spv_truthy(v) ? 1 : 0;
		return 0;
	case SPV_INT:
		*out = spv_as_int(v, 0);
		return 0;
	case SPV_FLOAT:
		*out = (int64_t)spv_as_float(v, 0.0);
		return 0;
	case SPV_STR:
		*out = sp_to_int(spv_as_str(v));
		return sp_err() ? -1 : 0;
	default:
		sp_raise(&TypeError, "int() argument must be a string, a bytes-like object or a "
			 "real number");
		return -1;
	}
}

/**
 * @brief Builds the indexing options of this project.
 *
 * The exclusions the registry declares, plus one per corpus living inside
 * this one (a tree that owns a corpus is never part of another), then
 * --include-build and --max-files when declared.
 *
 * @return The command-line options; NULL with a pending error on failure.
 * @exception ValueError when the declared "max_files" is not a number.
 */

Strv *corpus_search_reindex_options(void)
{
	Strv *excludes = Strv::create();
	Strv *opts = Strv::create();
	Strv *below;
	Map *corpora;
	sp_val *projects, *spec, *item;
	const char *root;
	size_t i;

	projects = corpus_registry_load_projects();
	if (!projects)
		return NULL;

	spec = session_spec(projects);

	SPV_LIST_FOREACH(spv_get(spec, "exclude"), item)
		excludes->push(spv_to_str(item));

	/*
	 * As a path relative to the corpus root, not a bare name: a bare name is
	 * skipped wherever it occurs, and a component usually shares its name
	 * with a directory the corpus needs.
	 */

	root = sp_path_realpath(session_workspace_corpus_root());
	corpora = corpus_registry_corpora_below(projects, session_workspace_corpus_root());
	below = Map::keys(corpora);

	for (i = 0; i < below->len; i++) {
		const char *path = static_cast<const char*>(corpora->get(below->items[i]));
		const char *rel = sp_path_relpath(path, root);

		if (excludes->contains(rel) ||
		    excludes->contains(sp_path_basename(path)))
			continue;

		excludes->push(sp_path_join(".", rel, NULL));
	}

	for (i = 0; i < excludes->len; i++) {
		opts->push("--exclude");
		opts->push(excludes->items[i]);
	}

	if (spv_truthy(spv_get(spec, "include_build")))
		opts->push("--include-build");

	/* A tree larger than the indexer's runaway guard says so in the registry. */

	if (spv_truthy(spv_get(spec, "max_files"))) {
		int64_t n;

		if (to_int(spv_get(spec, "max_files"), &n) < 0)
			return NULL;

		opts->push("--max-files");
		opts->push(sp_int_str(n));
	}

	return opts;
}

/**
 * @brief Builds the command that rebuilds this corpus's index.
 *
 * It indexes the corpus root, never the directory the tools run in, into the
 * collection this session queries.
 *
 * @return The argument vector, program first; NULL with a pending error on
 *         failure.
 * @exception ValueError when the declared "max_files" is not a number.
 */

Strv *corpus_search_reindex_command(void)
{
	bool curated = sp_streq(CorpusSearchCorpus::indexer(), "buildsystem");
	Strv *argv, *options;

	argv = Strv::of(sp_app_program("spear-corpus"), curated ? "index" : "index-dir",
			  session_workspace_corpus_root(), NULL);

	options = corpus_search_reindex_options();
	if (!options)
		return NULL;

	argv->extend(options);
	argv->push("--collection");
	argv->push(session_workspace_collection_name());

	return argv;
}
