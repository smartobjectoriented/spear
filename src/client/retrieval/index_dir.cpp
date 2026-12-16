/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Generic directory indexer for the ad-hoc mode: walks any source tree,
 * refuses to build a truncated index, and swaps a staged collection in at
 * the end.
 */

#include <client/retrieval/index_dir.h>

#include <client/state/state_paths.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <client/retrieval/embedding.h>
#include <client/retrieval/index_corpus.h>
#include <client/retrieval/vector_store.h>

SP_EXC_DEFINE(TreeTruncated, Exception);

static const char usage_text[] =
	"Generic directory indexer for SPEAR ad-hoc mode.\n"
	"\n"
	"Indexes ANY source tree (current directory by default) into a vector\n"
	"collection named adhoc_<md5(realpath)[:8]>, unless ``--collection`` names a\n"
	"registered collection explicitly. The default is the same tag scheme used by\n"
	"cli/session_workspace.c for ad-hoc history/memories, so the chat picks the\n"
	"index up automatically on the next launch (or right after /reindex).\n"
	"\n"
	"Usage:\n"
	"    spear-index [root] [--max-files N] [--exclude DIR]... [--collection NAME]\n"
	"    # root defaults to the current directory\n"
	"    # --max-files: raise/lower the file cap (default 60000, env\n"
	"    #   SPEAR_INDEX_MAX_FILES). It is a runaway guard, not a scope tool:\n"
	"    #   truncation is silent in the index and invisible in the answers, so\n"
	"    #   use --exclude to decide what belongs in a corpus. Hitting the cap is\n"
	"    #   now an ERROR, not a warning: see TreeTruncated.\n"
	"    # --allow-partial: build the truncated index anyway (deliberate only)\n"
	"    # --exclude: directory to skip (repeatable). A bare name (\"lvgl\")\n"
	"    #   skips every directory so named, wherever it sits; a path\n"
	"    #   (\"./linux\", \"doc/build\") skips that one directory, relative to\n"
	"    #   the root being indexed.\n"
	"    # --collection: explicit destination collection for a registered corpus";

static bool configured;
static const char *root_dir;
static const char *tag;
static const char *collection_name;
static const char *db_path;
static bool allow_partial;
static int64_t max_files;
static Set *skip_dirs;
static Set *skip_rel_paths;

/**
 * @brief Derives the settings from the program's arguments on first use.
 *
 * @return 0; -1 with a pending error on failure.
 */

static int ensure_configured(void)
{
	if (configured)
		return 0;

	return index_dir_configure(Strv::slice(sp_app_argv(), 1, SP_END));
}

/**
 * @brief Gives the file cap the walk was configured with.
 *
 * @return The cap.
 */

static int64_t cap(void)
{
	if (ensure_configured() < 0)
		sp_err_clear();

	return max_files;
}

/**
 * @brief Orders [name, count] lists, largest count first.
 *
 * @param a    First list.
 * @param b    Second.
 * @param ctx  Unused.
 * @return Negative when a comes first.
 */

static int count_cmp(const void *a, const void *b, void *ctx)
{
	int64_t x = spv_as_int(spv_at((const sp_val *)a, 1), 0);
	int64_t y = spv_as_int(spv_at((const sp_val *)b, 1), 0);

	return x > y ? -1 : x < y;
}

/**
 * @brief Writes the refusal printed when the file cap is reached.
 *
 * @param payload  Payload of the TreeTruncated error.
 * @return The message: the cap, what to do about it, and the eight top-level
 *         directories that filled it with their file counts.
 */

char *tree_truncated_report(const sp_val *payload)
{
	sp_val *counts = spv_dict(), *pair, *tops = spv_list(), *entry;
	Strv *lines = Strv::create();
	const char *k;
	size_t i;

	SPV_LIST_FOREACH(spv_get(payload, "files"), pair) {
		Strv *parts = sp_split(spv_str_or(spv_at(pair, 1), ""), "/");
		const char *top = parts->items[0];

		spv_set_int(counts, top, spv_get_int(counts, top, 0) + 1);
	}

	lines->push(sp_fmt("ERROR: file cap reached (%lld) — REFUSING to build a partial "
				   "index.", (long long)cap()));
	lines->push("  The walk stopped mid-tree, so what it collected is not a sample of "
			    "the corpus,");
	lines->push("  it is whichever directories came first. The existing index is left "
			    "untouched.");
	lines->push("  Fix it with --exclude DIR (vendored trees usually belong in their "
			    "own corpus),");
	lines->push("  raise --max-files N, or accept a partial index on purpose with "
			    "--allow-partial.");
	lines->push("  Reached so far, by top-level directory:");

	SPV_DICT_FOREACH(counts, k, entry)
		spv_append(tops, spv_list_of(2, spv_str(k), entry));

	/* Largest first; equal counts keep the order they were first seen in. */

	spv_sort(tops, count_cmp, NULL);
	for (i = 0; i < spv_len(tops) && i < 8; i++) {
		entry = spv_at(tops, (int64_t)i);
		lines->push(sp_fmt("    %6lld  %s", (long long)spv_as_int(spv_at(entry, 1), 0),
					   spv_as_str(spv_at(entry, 0))));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Reads an integer the way the command line and the environment give it.
 *
 * @param text  Text of the number.
 * @param out   Receives the value.
 * @return 0; -1 with a pending ValueError when it is not an integer.
 */

static int parse_int(const char *text, int64_t *out)
{
	if (!sp_parse_int(sp_strip(text), out))
		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(text));

	return 0;
}

/**
 * @brief Reads a command line.
 *
 * --help and -h print the usage and stop the program: asking for the usage
 * must not write a collection. Unknown flags are ignored.
 *
 * @param argv  Arguments, program name excluded.
 * @return What was read; NULL with a pending error on failure.
 * @exception SystemExit with status 0 after printing the usage.
 * @exception ValueError when the value of --max-files is not an integer.
 */

struct index_dir_parse_args_result *index_dir_parse_args(const Strv *argv)
{
	struct index_dir_parse_args_result *r = SP_NEW(struct index_dir_parse_args_result);
	size_t i;

	r->excludes = Strv::create();
	for (i = 0; argv && i < argv->len; i++) {
		const char *a = argv->items[i];

		/* A request for the usage text must not write a collection. */

		if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
			printf("%s\n", usage_text);

			return static_cast<struct index_dir_parse_args_result*>(sp_raise_with(&SystemExit, spv_int(0), "0"));
		}

		if (!strcmp(a, "--max-files")) {
			if (parse_int(i + 1 < argv->len ? argv->items[++i] : "8000", &r->max_files) < 0)
				return NULL;
		} else if (!strcmp(a, "--exclude")) {
			r->excludes->push(i + 1 < argv->len ? argv->items[++i] : "");
		} else if (!strcmp(a, "--collection")) {
			r->collection = i + 1 < argv->len ? argv->items[++i] : "";
		} else if (!strcmp(a, "--include-build")) {
			r->include_build = true;
		} else if (!strcmp(a, "--allow-partial")) {
			r->allow_partial = true;
		} else if (!sp_startswith(a, "-") && !r->root) {
			r->root = a;
		}
	}

	return r;
}

/**
 * @brief Derives every setting of the indexer from arguments.
 *
 * Replaces what was derived from the program's own arguments.
 *
 * @param argv  Arguments, program name excluded.
 * @return 0; -1 with a pending error on failure.
 * @exception SystemExit as index_dir_parse_args().
 * @exception ValueError when --max-files or SPEAR_INDEX_MAX_FILES is not an
 *            integer.
 */

int index_dir_configure(const Strv *argv)
{
	struct index_dir_parse_args_result *r = index_dir_parse_args(argv);
	const char *env;
	size_t i;

	if (!r)
		return -1;

	root_dir = sp_path_realpath(r->root ? r->root : sp_or(sp_fs_getcwd(), "."));
	sp_err_clear();
	tag = sp_slice(sp_md5_hex(root_dir), 0, 8);
	collection_name = !sp_empty(r->collection) ? r->collection : sp_cat("adhoc_", tag, NULL);

	/* SPEAR_DB_PATH keeps a test or a container from writing into the live store. */

	env = sp_env_get("SPEAR_DB_PATH", NULL);
	db_path = !sp_empty(env) ? env : VectorStore::dir_in(state_paths_state_dir());
	allow_partial = r->allow_partial;
	max_files = r->max_files;
	if (!max_files && parse_int(sp_env_get("SPEAR_INDEX_MAX_FILES", "60000"), &max_files) < 0)
		return -1;

	skip_dirs = Set::of(".git", ".svn", "build", "out", "output", "tmp", "dist", "__pycache__",
			      "node_modules", ".cache", ".vscode", ".idea", NULL);
	skip_rel_paths = Set::create();

	/*
	 * An exclusion spelled with a separator names one directory relative to
	 * the root; a bare name skips every directory so named.
	 */

	for (i = 0; i < r->excludes->len; i++) {
		const char *e = r->excludes->items[i];

		if (strchr(e, '/'))
			Set::add(skip_rel_paths, sp_path_normpath(e));
		else
			Set::add(skip_dirs, e);
	}

	/*
	 * --include-build indexes a build/ tree of recipes without its huge
	 * generated work directories.
	 */

	if (r->include_build) {
		const char *heavy[] = { "tmp", "sstate-cache", "downloads", "cache", "deploy" };

		Set::del(skip_dirs, "build");
		for (i = 0; i < SP_ARRAY_LEN(heavy); i++)
			Set::add(skip_rel_paths, sp_path_join("build", heavy[i], NULL));
	}

	configured = true;

	return 0;
}

/**
 * @brief Gives the tree being indexed.
 *
 * @return The root named by the arguments, else the current directory, with
 *         its symbolic links resolved.
 */

const char *index_dir_root(void)
{
	if (ensure_configured() < 0)
		sp_err_clear();

	return root_dir;
}

/**
 * @brief Gives the tag of the tree.
 *
 * @return The first eight hex digits of the MD5 of index_dir_root().
 */

const char *index_dir_tag(void)
{
	if (ensure_configured() < 0)
		sp_err_clear();

	return tag;
}

/**
 * @brief Gives the collection the index is written to.
 *
 * @return The one named by --collection, else "adhoc_" followed by the tag.
 */

const char *index_dir_collection_name(void)
{
	if (ensure_configured() < 0)
		sp_err_clear();

	return collection_name;
}

/**
 * @brief Gives the directory of the vector store.
 *
 * @return SPEAR_DB_PATH, else the store directory of the state
 *         directory (VectorStore::dir_in()).
 */

const char *index_dir_db_path(void)
{
	if (ensure_configured() < 0)
		sp_err_clear();

	return db_path;
}

/**
 * @brief Tells whether a truncated index is built on purpose.
 *
 * @return true when --allow-partial was given.
 */

bool index_dir_allow_partial(void)
{
	if (ensure_configured() < 0)
		sp_err_clear();

	return allow_partial;
}

/**
 * @brief Gives the file cap.
 *
 * @return The value of --max-files, else SPEAR_INDEX_MAX_FILES, else 60000.
 */

int64_t index_dir_max_files(void)
{
	return cap();
}

/**
 * @brief Gives the extensions indexed.
 *
 * @return The extensions, dot included.
 */

const Set *index_dir_extensions(void)
{
	static Set *s;

	if (!s)
		s = Set::of(".c", ".h", ".S", ".s", ".cpp", ".hpp", ".cc", ".py", ".sh", ".pl", ".mk",
			      ".cmake", ".md", ".rst", ".txt", ".dts", ".dtsi", ".its", ".cfg", ".conf",
			      ".ini", ".yaml", ".yml", ".json", ".bb", ".bbclass", ".bbappend", ".inc",
			      NULL);

	return s;
}

/**
 * @brief Gives the file names indexed whatever their extension.
 *
 * @return The names.
 */

const Set *index_dir_basenames(void)
{
	static Set *s;

	if (!s)
		s = Set::of("Makefile", "Kconfig", "Kbuild", "Dockerfile", "README", "defconfig",
			      "CMakeLists.txt", NULL);

	return s;
}

/**
 * @brief Gives the directory names the walk never enters.
 *
 * The built-in names, plus the --exclude values without a separator, minus
 * "build" under --include-build.
 *
 * @return The names.
 */

const Set *index_dir_skip_dirs(void)
{
	if (ensure_configured() < 0)
		sp_err_clear();

	return skip_dirs;
}

/*
 * Build-generated pristine and backup snapshots duplicate real source. ".0"
 * is deliberately not here: it collides with version directories.
 */

/**
 * @brief Gives the directory suffixes of pristine and backup snapshots, never entered.
 *
 * @return The suffixes, dot included.
 */

const Strv *index_dir_skip_dir_suffixes(void)
{
	static Strv *v;

	if (!v)
		v = Strv::of(".back", ".pristine", ".GOOD", ".orig", ".bak", NULL);

	return v;
}

/**
 * @brief Gives the single directories the walk never enters.
 *
 * The --exclude values spelled with a separator, normalised, plus the
 * generated subtrees of build/ under --include-build.
 *
 * @return The paths, relative to the root.
 */

const Set *index_dir_skip_rel_paths(void)
{
	if (ensure_configured() < 0)
		sp_err_clear();

	return skip_rel_paths;
}

/**
 * @brief Decides whether the walk stays out of a directory.
 *
 * @param name     Name of the directory.
 * @param relpath  Its path relative to the root.
 * @return true to skip it.
 */

bool index_dir_skip_dir(const char *name, const char *relpath)
{
	const Strv *suffixes = index_dir_skip_dir_suffixes();
	size_t i;

	if (Set::has(index_dir_skip_dirs(), name))
		return true;

	for (i = 0; i < suffixes->len; i++)
		if (sp_endswith(name, suffixes->items[i]))
			return true;

	return Set::has(index_dir_skip_rel_paths(), relpath);
}

/**
 * @brief Decides whether a file is indexed, on its name alone.
 *
 * @param name  File name.
 * @return true for a known base name, a name ending in "_defconfig" or an
 *         indexed extension.
 */

bool index_dir_wanted(const char *name)
{
	char *ext;

	if (Set::has(index_dir_basenames(), name) || sp_endswith(name, "_defconfig"))
		return true;

	sp_path_splitext(name, NULL, &ext);

	return Set::has(index_dir_extensions(), ext);
}

/**
 * @brief Visits one directory of the walk: prunes it, then keeps its files.
 *
 * @param ctx    The file list (Vec *).
 * @param entry  Directory.
 * @return 0 to go on; -1 with TreeTruncated pending when the cap is reached.
 */

static int collect_visit(void *ctx, struct sp_walk_entry *entry)
{
	Vec *files = static_cast<Vec*>(ctx);
	Strv *dirs = Strv::create();
	const char *root = index_dir_root();
	size_t i;

	for (i = 0; i < entry->dirnames->len; i++) {
		const char *d = entry->dirnames->items[i];
		char *rel = sp_path_relpath(sp_path_join(entry->dirpath, d, NULL), root);

		if (!index_dir_skip_dir(d, rel))
			dirs->push(d);
	}

	entry->dirnames->clear();
	entry->dirnames->extend(dirs);

	for (i = 0; i < entry->filenames->len; i++) {
		const char *n = entry->filenames->items[i];
		char *p;
		int64_t size;
		struct index_dir_file *f;

		if (!index_dir_wanted(n))
			continue;

		p = sp_path_join(entry->dirpath, n, NULL);
		size = sp_fs_getsize(p);
		if (size < 0) {
			sp_err_clear();
			continue;
		}

		if (size > INDEX_DIR_MAX_FILE_BYTES)
			continue;

		f = SP_NEW(struct index_dir_file);
		f->path = p;
		f->relpath = sp_path_relpath(p, root);
		files->push(f);

		if ((int64_t)files->len >= index_dir_max_files() && !index_dir_allow_partial()) {
			sp_val *pairs = spv_list();
			size_t j;

			for (j = 0; j < files->len; j++) {
				struct index_dir_file *g = static_cast<struct index_dir_file*>(files->items[j]);

				spv_append(pairs, spv_list_of(2, spv_str(g->path), spv_str(g->relpath)));
			}

			sp_raise_with(&TreeTruncated, spv_dict_of("files", pairs, NULL),
				      "file cap reached");

			return -1;
		}
	}

	return 0;
}

/**
 * @brief Walks the root for the files to index.
 *
 * Files larger than INDEX_DIR_MAX_FILE_BYTES, or that cannot be examined,
 * are left out.
 *
 * @return The files (struct index_dir_file *); NULL with a pending error on
 *         failure.
 * @exception TreeTruncated when the file cap is reached and a partial index
 *            is not allowed.
 */

Vec *index_dir_collect(void)
{
	Vec *files = Vec::create();

	if (ensure_configured() < 0)
		return NULL;

	if (sp_fs_walk_each(index_dir_root(), false, collect_visit, files) < 0)
		return NULL;

	return files;
}

/**
 * @brief Builds the index: chunk, embed, add to a staged collection, swap.
 *
 * @param files  Files collected (struct index_dir_file *).
 * @return 0; -1 with a pending error on failure.
 */

static int build(Vec *files)
{
	VectorStore *client;
	VectorCollection *coll;
	Strv *docs = Strv::create(), *ids = Strv::create();
	sp_val *metas = spv_list();
	VectorStoreVectors *vecs;
	size_t i, n;

	client = VectorStore::open(index_dir_db_path());
	if (!client)
		return -1;

	coll = embedding_staged_collection(client, index_dir_collection_name(), NULL);
	if (!coll)
		return -1;

	for (i = 0; i < files->len; i++) {
		struct index_dir_file *f = static_cast<struct index_dir_file*>(files->items[i]);
		char *content = sp_fs_read_text_ex(f->path, SP_DECODE_REPLACE, false);

		if (!content) {
			if (!sp_err_is(&OSError))
				return -1;

			sp_err_clear();
			continue;
		}

		if (sp_empty(sp_strip(content)))
			continue;

		if ((int64_t)sp_cplen(content) <= INDEX_CORPUS_CHUNK_SIZE) {
			docs->push(sp_fmt("# File: %s\n\n%s", f->relpath, content));
			ids->push(sp_slice(sp_md5_hex(f->relpath), 0, 16));
			spv_append(metas, spv_dict_of("filepath", spv_str(f->relpath), "chunk",
						      spv_str("full"), NULL));
		} else {
			sp_val *chunks = index_corpus_chunk_text(content, f->relpath,
								 INDEX_CORPUS_CHUNK_SIZE,
								 INDEX_CORPUS_CHUNK_OVERLAP);
			size_t j;

			for (j = 0; j < spv_len(chunks); j++) {
				sp_val *ch = spv_at(chunks, (int64_t)j);
				long long start = (long long)spv_get_int(ch, "start_line", 0);
				long long end = (long long)spv_get_int(ch, "end_line", 0);

				docs->push(sp_fmt("# File: %s (lines %lld-%lld)\n\n%s",
							  f->relpath, start, end,
							  spv_get_str(ch, "text")));
				ids->push(sp_slice(sp_md5_hex(sp_fmt("%s:%zu", f->relpath, j)),
							   0, 16));
				spv_append(metas, spv_dict_of("filepath", spv_str(f->relpath), "chunk",
							      spv_str(sp_fmt("%lld-%lld", start, end)),
							      NULL));
			}
		}
	}

	vecs = embedding_embed_documents(docs, NULL, EMBEDDING_BATCH_SIZE, true);
	if (!vecs && sp_err())
		return -1;

	n = docs->len;
	for (i = 0; i < n; i += 100) {
		size_t end = i + 100 < n ? i + 100 : n;

		if (coll->add(Strv::slice(ids, (int64_t)i, (int64_t)end),
					  Strv::slice(docs, (int64_t)i, (int64_t)end),
					  spv_slice(metas, (int64_t)i, (int64_t)end),
					  vecs ? vecs->data + i * vecs->dim : NULL,
					  vecs ? vecs->dim : 0) < 0)
			return -1;

		printf("  indexed %zu/%zu\r", end, n);
	}

	if (!embedding_commit_staged(client, index_dir_collection_name()))
		return -1;

	printf("\nDone: %zu chunks in %s\n", n, index_dir_collection_name());
	VectorStore::close(client);

	return 0;
}

/**
 * @brief Entry point of `spear-chat corpus index-dir`.
 *
 * Builds the index in a working collection and swaps it in at the end, so a
 * failure leaves the previous index intact.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 on success, 2 when the file cap refused the tree, 1 when
 *         indexing failed.
 */

int index_dir_main(int argc, char **argv)
{
	Vec *files;

	if (index_dir_configure(Strv::from_argv(argc - 1, argv + 1)) < 0) {
		if (sp_err_is(&SystemExit))
			return (int)spv_as_int(sp_err_payload(), 0);

		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	printf("Indexing %s\n  -> collection %s\n", index_dir_root(), index_dir_collection_name());
	files = index_dir_collect();
	if (!files) {
		if (sp_err_is(&TreeTruncated)) {
			/*
			 * A truncated index answers confidently from whichever directory
			 * the walk reached first: refuse, and leave the previous index
			 * intact.
			 */

			fflush(stdout);
			fprintf(stderr, "%s\n", tree_truncated_report(sp_err_payload()));

			return 2;
		}

		fflush(stdout);
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	printf("  %zu files\n", files->len);
	if (build(files) < 0) {
		fflush(stdout);
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}

