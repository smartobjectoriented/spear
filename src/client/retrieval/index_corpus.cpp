/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Indexes a build-system checkout into the vector store: a curated walk of
 * recipes, configuration, documentation, scripts and a few source trees, cut
 * into overlapping chunks of lines and embedded into a staged collection.
 */

#include <client/retrieval/index_corpus.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <client/retrieval/embedding.h>
#include <client/retrieval/vector_store.h>

static const char usage_text[] =
	"Index a build-system checkout into a vector store.\n"
	"Run once, or again after the tree changes, to rebuild the index.";

static bool configured;
static const char *project_root;
static const char *db_path;
static const char *collection_name;

/**
 * @brief Gives the extensions indexed as text.
 *
 * @return The extensions, dot included.
 */

const struct sp_set *index_corpus_text_extensions(void)
{
	static struct sp_set *s;

	if (!s)
		s = sp_set_of(".bbclass", ".bb", ".bbappend", ".inc", ".conf", ".its", ".sh", ".py",
			      ".txt", ".cfg", ".md", ".rst", ".ini", NULL);

	return s;
}

/**
 * @brief Gives the directory names the walk never enters.
 *
 * @return The names.
 */

const struct sp_set *index_corpus_skip_dirs(void)
{
	static struct sp_set *s;

	if (!s)
		s = sp_set_of("tmp", "cache", "bitbake", "__pycache__", ".git", NULL);

	return s;
}

/**
 * @brief Gives the file names never indexed.
 *
 * @return The names.
 */

const struct sp_set *index_corpus_skip_names(void)
{
	static struct sp_set *s;

	if (!s)
		s = sp_set_of("COPYING", "LICENSE", "COPYING.linux", NULL);

	return s;
}

/*
 * The .c and .h files of avz/ are indexed for "where in the code" questions;
 * linux/ and u-boot/ hold whole kernel trees that would drown the index.
 */

/**
 * @brief Gives the source trees whose .c and .h files are indexed too.
 *
 * @return The prefixes, relative to the checkout, each ending with "/".
 */

const struct sp_strv *index_corpus_source_dirs(void)
{
	static struct sp_strv *v;

	if (!v)
		v = sp_strv_of("avz/", NULL);

	return v;
}

/**
 * @brief Gives the embedded third-party trees left out of the source trees.
 *
 * @return The prefixes, relative to the checkout.
 */

const struct sp_strv *index_corpus_source_skip(void)
{
	static struct sp_strv *v;

	if (!v)
		v = sp_strv_of("avz/net/lwip", "avz/include/net/lwip", "avz/fs/fat", "avz/include/fat",
			       NULL);

	return v;
}

/**
 * @brief Gives the directory names skipped under scripts/, besides the general ones.
 *
 * @return The names.
 */

const struct sp_set *index_corpus_scripts_skip_dirs(void)
{
	static struct sp_set *s;

	if (!s)
		s = sp_set_of(".venv", "venv", "node_modules", ".git", "__pycache__", NULL);

	return s;
}

/**
 * @brief Reads the tree and the collection out of command-line arguments.
 *
 * Unknown flags are skipped, not taken as the tree; so is the value of
 * --exclude.
 *
 * @param argv        Arguments, program name excluded.
 * @param root        Receives the first argument that is not a flag; NULL
 *                    when there is none.
 * @param collection  Receives the value of --collection; NULL when absent.
 */

void index_corpus_parse_args(const struct sp_strv *argv, const char **root,
			     const char **collection)
{
	size_t i;

	*root = NULL;
	*collection = NULL;
	for (i = 0; argv && i < argv->len; i++) {
		const char *a = argv->items[i];

		if (!strcmp(a, "--collection"))
			*collection = i + 1 < argv->len ? argv->items[++i] : NULL;
		else if (!strcmp(a, "--exclude"))
			i++;
		else if (!sp_startswith(a, "-") && !*root)
			*root = a;
	}
}

/**
 * @brief Derives the tree, the store and the collection from arguments.
 *
 * Replaces what was derived from the program's own arguments.
 *
 * @param argv  Arguments, program name excluded.
 */

void index_corpus_configure(const struct sp_strv *argv)
{
	const char *root, *collection, *env;

	index_corpus_parse_args(argv, &root, &collection);
	project_root = sp_path_abspath(root ? root : sp_or(sp_fs_getcwd(), "."));
	sp_err_clear();
	env = sp_env_get("SPEAR_DB_PATH", NULL);
	db_path = !sp_empty(env) ? env : vector_store_dir_in(sp_app_dir());
	collection_name = collection
				  ? collection
				  : sp_cat("adhoc_",
					   sp_slice(sp_md5_hex(sp_path_realpath(project_root)), 0, 8),
					   NULL);
	configured = true;
}

/**
 * @brief Derives the settings from the program's arguments on first use.
 */

static void ensure_configured(void)
{
	if (!configured)
		index_corpus_configure(sp_strv_slice(sp_app_argv(), 1, SP_END));
}

/**
 * @brief Gives the checkout being indexed.
 *
 * @return The tree named by the arguments, else the current directory, made
 *         absolute.
 */

const char *index_corpus_project_root(void)
{
	ensure_configured();

	return project_root;
}

/**
 * @brief Gives the directory of the vector store.
 *
 * @return SPEAR_DB_PATH, else the store directory of the application
 *         directory (vector_store_dir_in()).
 */

const char *index_corpus_db_path(void)
{
	ensure_configured();

	return db_path;
}

/**
 * @brief Gives the collection the index is written to.
 *
 * @return The one named by --collection, else "adhoc_" followed by the first
 *         eight hex digits of the MD5 of the checkout's resolved path.
 */

const char *index_corpus_collection_name(void)
{
	ensure_configured();

	return collection_name;
}

/**
 * @brief Tells whether a file is text of reasonable size.
 *
 * @param fpath  File.
 * @return false when the file is larger than INDEX_CORPUS_MAX_SCRIPT_BYTES,
 *         holds a NUL byte in its first 8192 bytes, or cannot be read.
 */

bool index_corpus_is_indexable_text(const char *fpath)
{
	int64_t size = sp_fs_getsize(fpath);
	struct sp_bytes *head;

	if (size < 0) {
		sp_err_clear();

		return false;
	}

	if (size > INDEX_CORPUS_MAX_SCRIPT_BYTES)
		return false;

	head = sp_fs_read_bytes_limit(fpath, 8192);
	if (!head) {
		sp_err_clear();

		return false;
	}

	return memchr(head->data, 0, head->len) == NULL;
}

/**
 * @brief Decides whether the curated walk keeps a file.
 *
 * Patches are kept only under the buildroot rootfs recipes, .c and .h files
 * only in the source trees, and otherwise the files with a text extension
 * that are neither skipped by name nor below a skipped directory.
 *
 * @param filepath  File, as a path below the checkout.
 * @return true to index it.
 */

bool index_corpus_should_index(const char *filepath)
{
	char *name = sp_path_basename(filepath), *ext;
	struct sp_strv *skips;
	const char *inside;
	size_t i;

	sp_path_splitext(name, NULL, &ext);

	/*
	 * Patches are left out except the buildroot rootfs ones: the defconfigs
	 * live there and answer "add package X to the rootfs" questions.
	 */

	if (!strcmp(ext, ".patch"))
		return sp_contains(filepath, "recipes-rootfs/buildroot/files");

	if (!strcmp(ext, ".c") || !strcmp(ext, ".h")) {
		char *rel = sp_path_relpath(filepath, index_corpus_project_root());

		sp_err_clear();
		for (i = 0; i < index_corpus_source_skip()->len; i++)
			if (sp_startswith(rel, index_corpus_source_skip()->items[i]))
				return false;

		for (i = 0; i < index_corpus_source_dirs()->len; i++)
			if (sp_startswith(rel, index_corpus_source_dirs()->items[i]))
				return true;

		return false;
	}

	if (sp_set_has(index_corpus_skip_names(), name))
		return false;

	/*
	 * Only the directories inside the project count: a checkout that itself
	 * lives under /tmp or a cache directory is still indexed.
	 */

	inside = sp_path_relpath(filepath, index_corpus_project_root());

	if (!inside || sp_startswith(inside, "..")) {
		sp_err_clear();
		inside = filepath;
	}

	inside = sp_cat("/", inside, NULL);
	skips = sp_set_items(index_corpus_skip_dirs());
	for (i = 0; i < skips->len; i++)
		if (sp_contains(inside, sp_cat("/", skips->items[i], "/", NULL)))
			return false;

	return sp_set_has(index_corpus_text_extensions(), ext);
}

/**
 * @brief Builds one chunk dict.
 *
 * @param text   Text of the chunk.
 * @param start  First line, from 1.
 * @param end    Last line.
 * @return {"text", "start_line", "end_line"}.
 */

static sp_val *chunk_of(const char *text, int64_t start, int64_t end)
{
	return spv_dict_of("text", spv_str(text), "start_line", spv_int(start), "end_line",
			   spv_int(end), NULL);
}

/**
 * @brief Cuts a text into chunks of whole lines that overlap.
 *
 * A chunk still larger than INDEX_CORPUS_MAX_CHUNK_CHARS, which a single
 * very long line produces, is cut every `chunk_size` characters, each piece
 * keeping the line range of the whole.
 *
 * @param text        Text to cut.
 * @param filepath    Path of the file; not used.
 * @param chunk_size  Characters per chunk (INDEX_CORPUS_CHUNK_SIZE by default).
 * @param overlap     Characters repeated (INDEX_CORPUS_CHUNK_OVERLAP by default).
 * @return A list of dicts with "text", "start_line" and "end_line", the
 *         lines counted from 1.
 */

sp_val *index_corpus_chunk_text(const char *text, const char *filepath, int64_t chunk_size,
				int64_t overlap)
{
	struct sp_strv *lines = sp_split(text, "\n"), *current = sp_strv_new();
	sp_val *chunks = spv_list(), *capped = spv_list(), *ch;
	int64_t current_size = 0, i;

	for (i = 0; i < (int64_t)lines->len; i++) {
		const char *line = lines->items[i];
		int64_t line_len = (int64_t)sp_cplen(line) + 1;

		if (current_size + line_len > chunk_size && current->len) {
			struct sp_strv *kept = sp_strv_new();
			int64_t kept_size = 0;
			size_t j;

			spv_append(chunks, chunk_of(sp_join("\n", current),
						    i - (int64_t)current->len + 1, i));
			for (j = current->len; j-- > 0;) {
				int64_t n = (int64_t)sp_cplen(current->items[j]) + 1;

				if (kept_size + n > overlap)
					break;

				sp_strv_insert(kept, 0, current->items[j]);
				kept_size += n;
			}

			current = kept;
			current_size = kept_size;
		}

		sp_strv_push(current, line);
		current_size += line_len;
	}

	if (current->len)
		spv_append(chunks, chunk_of(sp_join("\n", current),
					    (int64_t)lines->len - (int64_t)current->len + 1,
					    (int64_t)lines->len));

	/*
	 * A single line longer than the chunk size still lands in one chunk:
	 * whatever stays too large is cut hard, keeping its line range.
	 */

	SPV_LIST_FOREACH(chunks, ch) {
		const char *t = spv_get_str(ch, "text");
		int64_t len = (int64_t)sp_cplen(t), at;

		if (len <= INDEX_CORPUS_MAX_CHUNK_CHARS) {
			spv_append(capped, ch);
			continue;
		}

		for (at = 0; at < len; at += chunk_size) {
			sp_val *piece = spv_copy(ch);

			spv_set(piece, "text", spv_str(sp_cpslice(t, at, at + chunk_size)));
			spv_append(capped, piece);
		}
	}

	return capped;
}

/**
 * @brief Names the part of the build system a file belongs to.
 *
 * @param relpath  Path relative to the checkout.
 * @return The category, "other" when no rule matches.
 */

const char *index_corpus_classify_file(const char *relpath)
{
	static const char *const prefixes[][2] = {
		{ "build/meta-bsp/", "bsp" },
		{ "build/meta-linux/", "kernel" },
		{ "build/meta-uboot/", "uboot" },
		{ "build/meta-atf/", "atf-optee" },
		{ "build/meta-so3/", "avz-so3" },
		{ "build/meta-rootfs/", "rootfs" },
		{ "build/meta-filesystem/", "filesystem" },
		{ "build/meta-torizon/", "torizon" },
		{ "build/meta-usr/", "userspace" },
		{ "build/meta/", "core-bitbake" },
		{ "build/meta-", "product-layer" },
		{ "build/conf/", "build-config" },
		{ "scripts/", "scripts" },
		{ "home_assistant/", "home-assistant" },
		{ "doc/", "documentation" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(prefixes); i++)
		if (sp_startswith(relpath, prefixes[i][0]))
			return prefixes[i][1];

	if (sp_contains(relpath, "/target/") && sp_endswith(relpath, ".its"))
		return "its-image";

	if (sp_startswith(relpath, "memory/"))
		return "project-knowledge";

	return "other";
}

/**
 * @brief Names the kind of a file after its extension.
 *
 * @param filepath  File.
 * @return The kind, "unknown" for an extension that has none.
 */

const char *index_corpus_file_type(const char *filepath)
{
	static const char *const map[][2] = {
		{ ".bbclass", "bitbake-class" },
		{ ".bb", "bitbake-recipe" },
		{ ".bbappend", "bitbake-append" },
		{ ".inc", "bitbake-include" },
		{ ".conf", "config" },
		{ ".its", "image-tree-source" },
		{ ".sh", "shell-script" },
		{ ".py", "python" },
		{ ".cfg", "kernel-config-fragment" },
		{ ".txt", "text" },
		{ ".md", "markdown" },
	};
	char *ext;
	size_t i;

	sp_path_splitext(filepath, NULL, &ext);
	for (i = 0; i < SP_ARRAY_LEN(map); i++)
		if (!strcmp(ext, map[i][0]))
			return map[i][1];

	return "unknown";
}

/**
 * @brief Adds one file to the list.
 *
 * @param files    List (struct index_corpus_file *).
 * @param path     Where to read it.
 * @param relpath  Its path relative to the checkout.
 */

static void add_file(struct sp_vec *files, const char *path, const char *relpath)
{
	struct index_corpus_file *f = SP_NEW(struct index_corpus_file);

	f->path = sp_strdup(path);
	f->relpath = sp_strdup(relpath);
	sp_vec_push(files, f);
}

/**
 * @brief Which files one walk of collect_files() keeps.
 */

enum walk_kind {
	WALK_CURATED, /**< Files should_index() keeps. */
	WALK_HOME,    /**< Every file of reasonable size. */
	WALK_DOC,     /**< .rst and .md files, outside _build. */
	WALK_SCRIPTS, /**< Text files of reasonable size. */
};

/**
 * @brief State of one walk of collect_files().
 */

struct walk_ctx {
	struct sp_vec *files;
	enum walk_kind kind;
};

/**
 * @brief Visits one directory of a walk: prunes it, then keeps its files.
 *
 * @param ctx    struct walk_ctx.
 * @param entry  Directory.
 * @return 0 to go on.
 */

static int walk_visit(void *ctx, struct sp_walk_entry *entry)
{
	struct walk_ctx *w = static_cast<struct walk_ctx*>(ctx);
	struct sp_strv *dirs = sp_strv_new();
	size_t i;

	for (i = 0; i < entry->dirnames->len; i++) {
		const char *d = entry->dirnames->items[i];

		if (sp_set_has(index_corpus_skip_dirs(), d))
			continue;

		if (w->kind == WALK_DOC && !strcmp(d, "_build"))
			continue;

		if (w->kind == WALK_SCRIPTS && sp_set_has(index_corpus_scripts_skip_dirs(), d))
			continue;

		sp_strv_push(dirs, d);
	}

	sp_strv_clear(entry->dirnames);
	sp_strv_extend(entry->dirnames, dirs);

	for (i = 0; i < entry->filenames->len; i++) {
		const char *fname = entry->filenames->items[i];
		char *fpath = sp_path_join(entry->dirpath, fname, NULL);
		char *rel = sp_path_relpath(fpath, index_corpus_project_root());
		int64_t size;

		switch (w->kind) {
		case WALK_CURATED:
			if (!index_corpus_should_index(fpath))
				continue;
			break;
		case WALK_HOME:
			/* A file that cannot be examined (a dangling link) is left out. */

			size = sp_fs_getsize(fpath);
			if (size < 0) {
				sp_err_clear();
				continue;
			}

			if (size > 100000)
				continue;
			break;
		case WALK_DOC:
			if (!sp_endswith(fname, ".rst") && !sp_endswith(fname, ".md"))
				continue;
			break;
		case WALK_SCRIPTS:
			if (!index_corpus_is_indexable_text(fpath))
				continue;
			break;
		}

		add_file(w->files, fpath, rel);
	}

	return 0;
}

/**
 * @brief Walks one tree of the checkout.
 *
 * @param files  List the files are added to.
 * @param top    Root of the walk.
 * @param kind   Which files to keep.
 * @return 0; -1 with a pending error on failure.
 */

static int walk(struct sp_vec *files, const char *top, enum walk_kind kind)
{
	struct walk_ctx w = { files, kind };

	return sp_fs_walk_each(top, false, walk_visit, &w);
}

/**
 * @brief Walks the checkout for the files to index.
 *
 * In this order: build/, the source trees, home_assistant/, doc/, a few
 * files of the root, the image tree sources, then scripts/.
 *
 * @return The files (struct index_corpus_file *); NULL with a pending error
 *         on failure.
 * @exception OSError when a file of home_assistant/ cannot be examined.
 */

struct sp_vec *index_corpus_collect_files(void)
{
	struct sp_vec *files = sp_vec_new();
	const char *root = index_corpus_project_root();
	const char *top_files[] = { "env.sh", "ci_env.sh", ".gitmodules" };
	const char *targets[] = { "linux/target", "torizon/target" };
	char *dir;
	size_t i, j;

	if (walk(files, sp_path_join(root, "build", NULL), WALK_CURATED) < 0)
		return NULL;

	for (i = 0; i < index_corpus_source_dirs()->len; i++) {
		char *srcdir = sp_rstrip_chars(index_corpus_source_dirs()->items[i], "/");

		if (walk(files, sp_path_join(root, srcdir, NULL), WALK_CURATED) < 0)
			return NULL;
	}

	dir = sp_path_join(root, "home_assistant", NULL);
	if (sp_fs_is_dir(dir) && walk(files, dir, WALK_HOME) < 0)
		return NULL;

	dir = sp_path_join(root, "doc", NULL);
	if (sp_fs_is_dir(dir) && walk(files, dir, WALK_DOC) < 0)
		return NULL;

	for (i = 0; i < SP_ARRAY_LEN(top_files); i++) {
		char *fpath = sp_path_join(root, top_files[i], NULL);

		if (sp_fs_is_file(fpath))
			add_file(files, fpath, top_files[i]);
	}

	for (i = 0; i < SP_ARRAY_LEN(targets); i++) {
		struct sp_strv *names;

		dir = sp_path_join(root, targets[i], NULL);
		if (!sp_fs_is_dir(dir))
			continue;

		names = sp_fs_listdir(dir);
		if (!names)
			return NULL;

		for (j = 0; j < names->len; j++)
			if (sp_endswith(names->items[j], ".its"))
				add_file(files, sp_path_join(dir, names->items[j], NULL),
					 sp_path_join(targets[i], names->items[j], NULL));
	}

	/*
	 * scripts/ keeps files without an extension on purpose (the shell helpers
	 * have none), so the guard against binaries is the content.
	 */

	dir = sp_path_join(root, "scripts", NULL);
	if (sp_fs_is_dir(dir) && walk(files, dir, WALK_SCRIPTS) < 0)
		return NULL;

	return files;
}

/**
 * @brief Orders category counts, largest first.
 *
 * @param a    First [name, count] list.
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
 * @brief Builds the index: collect, chunk, embed, add to a staged collection, swap.
 *
 * @return 0; -1 with a pending error on failure.
 */

static int run(void)
{
	const char *root = index_corpus_project_root();
	struct sp_vec *files;
	struct vector_store *client;
	struct vector_collection *collection;
	struct sp_strv *docs = sp_strv_new(), *ids = sp_strv_new();
	sp_val *metas = spv_list(), *m, *categories = spv_dict(), *sorted, *entry;
	struct vector_store_vectors *vecs;
	size_t i, n;
	const char *k;

	printf("Collecting files from %s ...\n", root);
	files = index_corpus_collect_files();
	if (!files)
		return -1;

	printf("Found %zu files to index\n", files->len);
	fflush(stdout);
	client = vector_store_open(index_corpus_db_path());
	if (!client)
		return -1;

	/*
	 * Built alongside: the live collection is replaced only once indexing
	 * has finished, so a crash leaves the old index intact.
	 */

	collection = embedding_staged_collection(client, index_corpus_collection_name(), NULL);
	if (!collection)
		return -1;

	for (i = 0; i < files->len; i++) {
		struct index_corpus_file *f = static_cast<struct index_corpus_file*>(files->items[i]);
		char *content = sp_fs_read_text_ex(f->path, SP_DECODE_REPLACE, false);
		const char *category, *ftype;

		if (!content) {
			printf("  SKIP %s: %s\n", f->relpath, sp_err_msg());
			sp_err_clear();
			continue;
		}

		if (sp_empty(sp_strip(content)))
			continue;

		category = index_corpus_classify_file(f->relpath);
		ftype = index_corpus_file_type(f->path);
		if ((int64_t)sp_cplen(content) <= INDEX_CORPUS_CHUNK_SIZE) {
			sp_strv_push(docs, sp_fmt("# File: %s\n# Type: %s | Category: %s\n\n%s",
						  f->relpath, ftype, category, content));
			sp_strv_push(ids, sp_slice(sp_md5_hex(f->relpath), 0, 16));
			spv_append(metas, spv_dict_of("filepath", spv_str(f->relpath),
						      "category", spv_str(category),
						      "filetype", spv_str(ftype),
						      "chunk", spv_str("full"), NULL));
		} else {
			sp_val *chunks = index_corpus_chunk_text(content, f->relpath,
								 INDEX_CORPUS_CHUNK_SIZE,
								 INDEX_CORPUS_CHUNK_OVERLAP);
			size_t j;

			for (j = 0; j < spv_len(chunks); j++) {
				sp_val *ch = spv_at(chunks, (int64_t)j);
				int64_t start = spv_get_int(ch, "start_line", 0);
				int64_t end = spv_get_int(ch, "end_line", 0);

				sp_strv_push(ids, sp_slice(sp_md5_hex(sp_fmt("%s:%zu", f->relpath, j)),
							   0, 16));
				sp_strv_push(docs, sp_fmt("# File: %s (lines %lld-%lld)\n# Type: %s | "
							  "Category: %s\n\n%s",
							  f->relpath, (long long)start, (long long)end,
							  ftype, category, spv_get_str(ch, "text")));
				spv_append(metas, spv_dict_of("filepath", spv_str(f->relpath),
							      "category", spv_str(category),
							      "filetype", spv_str(ftype),
							      "chunk", spv_str(sp_fmt("%lld-%lld",
										      (long long)start,
										      (long long)end)),
							      NULL));
			}
		}
	}

	printf("Indexing %zu chunks (embedder: %s) ...\n", docs->len, embedding_active_model());
	fflush(stdout);

	/*
	 * Everything is encoded at once, which keeps a GPU busy. No vectors means
	 * the store embeds batch by batch itself.
	 */

	vecs = embedding_embed_documents(docs, NULL, EMBEDDING_BATCH_SIZE, true);
	if (!vecs && sp_err())
		return -1;

	n = docs->len;
	for (i = 0; i < n; i += 100) {
		size_t end = i + 100 < n ? i + 100 : n;

		if (vector_collection_add(collection, sp_strv_slice(ids, (int64_t)i, (int64_t)end),
					  sp_strv_slice(docs, (int64_t)i, (int64_t)end),
					  spv_slice(metas, (int64_t)i, (int64_t)end),
					  vecs ? vecs->data + i * vecs->dim : NULL,
					  vecs ? vecs->dim : 0) < 0)
			return -1;

		printf("  Indexed %zu/%zu\n", end, n);
	}

	if (!embedding_commit_staged(client, index_corpus_collection_name()))
		return -1;

	printf("\nDone! %zu chunks indexed in %s\n", n, index_corpus_db_path());
	printf("Collection: %s\n", index_corpus_collection_name());

	SPV_LIST_FOREACH(metas, m) {
		const char *cat = spv_get_str(m, "category");

		spv_set_int(categories, cat, spv_get_int(categories, cat, 0) + 1);
	}

	sorted = spv_list();
	SPV_DICT_FOREACH(categories, k, entry)
		spv_append(sorted, spv_list_of(2, spv_str(k), entry));

	spv_sort(sorted, count_cmp, NULL);
	printf("\nChunks per category:\n");
	SPV_LIST_FOREACH(sorted, entry)
		printf("  %s: %lld\n", spv_as_str(spv_at(entry, 0)),
		       (long long)spv_as_int(spv_at(entry, 1), 0));

	vector_store_close(client);

	return 0;
}

/**
 * @brief Entry point of `spear-corpus index`: `[checkout] [--collection NAME]`.
 *
 * Builds the index in a working collection and swaps it in at the end, so a
 * failure leaves the previous index intact. --help and -h print the usage
 * and index nothing.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 on success, 1 when indexing failed.
 */

int index_corpus_main(int argc, char **argv)
{
	int i;

	/* A request for the usage text must not index a directory named "--help". */

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			printf("%s\n", usage_text);

			return 0;
		}
	}

	index_corpus_configure(sp_strv_from_argv(argc - 1, argv + 1));
	if (run() < 0) {
		fflush(stdout);
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}

