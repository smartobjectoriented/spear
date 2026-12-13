/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a command granted workspace write may still not change.
 *
 * The paths found here are bound back read-only on top of the read-write
 * bind of the workspace: the trees and the fingerprints beside them, found
 * by a walk over names cached per root, and the protected files a command
 * names in its own text or in the files it feeds or runs.
 */

#include <pthread.h>
#include <time.h>

#include <client/harness/safeguards/command_policy.h>
#include <client/harness/safeguards/target_policy.h>
#include <client/harness/safeguards/write_protection.h>
#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

/*
 * A build's own trees are its output, and not walked: the checkouts it
 * unpacks under build/tmp and the packages extracted under the build/ beside
 * a .config carry their own .git, which a rebuild deletes. They are also far
 * too large to walk before every command.
 */

static const char *const build_output_prefixes[] = { "tmp", "downloads", "sstate-cache" };

/*
 * Words that may name a file: split on whitespace, quotes and shell syntax,
 * and on `=` so that `T=x`, `of=x` and `F=x; ... $F` name x.
 */

#define WORD_SPLIT "[\\s'\"`;|&()<>=,:{}\\[\\]$]+"
#define MAX_WORDS 2000
#define MAX_SCANNED 200
#define SCAN_LIMIT (1 << 20)

/**
 * @brief One cached walk of a root.
 */

struct cached_trees {
	int64_t stamp;                 /**< modification time of the root, in ns */
	struct protected_trees *found;
};

static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sp_map *cache; /* root -> struct cached_trees * */

/*
 * A test runner runs the modules it imports, and a module this session wrote
 * is code the model wrote. Such a run gets no more authority than the model
 * has: the trees read-only. The project's own tests, unchanged, run as they
 * always did.
 */

static double started_at;

/**
 * @brief Records when the program started.
 *
 * Runs before the support library is initialised, so it reads the clock
 * itself.
 */

__attribute__((constructor)) static void record_start(void)
{
	struct timespec now;

	clock_gettime(CLOCK_REALTIME, &now);
	started_at = (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/**
 * @brief Builds a record that holds nothing.
 *
 * @return The record, its three lists empty.
 */

struct protected_trees *protected_trees_new(void)
{
	struct protected_trees *self = SP_NEW(struct protected_trees);

	self->git = sp_strv_new();
	self->outputs = sp_strv_new();
	self->control = sp_strv_new();

	return self;
}

/**
 * @brief Whether a name starts with one of the build's output prefixes.
 *
 * @param name  Directory name.
 * @return true on a match.
 */

static bool build_output(const char *name)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(build_output_prefixes); i++) {
		if (sp_startswith(name, build_output_prefixes[i]))
			return true;
	}

	return false;
}

/**
 * @brief Walks a root for what no command may write.
 *
 * What lies inside an output tree already found is bound with it, and is
 * not recorded again.
 *
 * @param root  Top of the walk.
 * @return What the root holds.
 */

static struct protected_trees *walk(const char *root)
{
	struct protected_trees *found = protected_trees_new();
	struct sp_set *git = sp_set_new();
	struct sp_strv *pending = sp_strv_of(root, NULL);
	struct sp_vec *inside_flags = sp_vec_new();

	sp_vec_push(inside_flags, NULL);

	while (pending->len) {
		const char *directory = pending->items[pending->len - 1];
		bool inside = inside_flags->items[inside_flags->len - 1] != NULL;
		struct sp_vec *entries;
		bool configured = false;
		size_t i;

		pending->len--;
		inside_flags->len--;
		entries = sp_fs_scandir(directory);

		if (!entries) {
			sp_err_clear();
			continue;
		}

		for (i = 0; i < entries->len; i++) {
			const struct sp_dirent *entry = static_cast<const struct sp_dirent*>(entries->items[i]);

			configured |= sp_streq(entry->name, ".config");
		}

		for (i = 0; i < entries->len; i++) {
			const struct sp_dirent *entry = static_cast<const struct sp_dirent*>(entries->items[i]);
			bool output;

			if (sp_streq(entry->name, ".git")) {
				sp_set_add(git, entry->path);

				if (sp_dirent_is_file(entry, false)) {
					const char *named = target_policy_gitdir_named_by(entry->path);

					if (!named)
						sp_err_clear();
					else if (*named)
						sp_set_add(git, named);
				}

				continue;
			}

			if (!sp_dirent_is_dir(entry, false)) {
				if (!inside && *target_policy_fingerprinted_tree(entry->path))
					sp_strv_push(found->control, entry->path);

				continue;
			}

			output = inside || sp_streq(entry->name, "generated") ||
				 target_policy_is_snapshot(sp_cat(entry->path, "/", NULL));

			if (output && !inside)
				sp_strv_push(found->outputs, entry->path);

			if (sp_streq(entry->name, "generated"))
				continue;

			if ((sp_streq(sp_path_basename(directory), "build") &&
			     build_output(entry->name)) ||
			    (sp_streq(entry->name, "build") && configured))
				continue;

			sp_strv_push(pending, entry->path);
			sp_vec_push(inside_flags, output ? (void *)1 : NULL);
		}
	}

	found->git = sp_set_items(git);
	sp_strv_sort(found->git);
	sp_strv_sort(found->outputs);
	sp_strv_sort(found->control);

	return found;
}

/**
 * @brief The protected trees under a root, walked once and then cached.
 *
 * Walked again when the root itself changes, or after
 * write_protection_forget(). A build's own output trees are not walked.
 *
 * @param root  Top of the tree to walk.
 * @return What the root holds; an empty record when the root cannot be
 *         looked at.
 */

struct protected_trees *write_protection_trees(const char *root)
{
	struct cached_trees *cached;
	struct sp_stat state;
	struct protected_trees *found;

	root = root ? root : "";

	if (sp_fs_stat(root, &state) < 0) {
		sp_err_clear();

		return protected_trees_new();
	}

	pthread_mutex_lock(&cache_lock);
	cached = static_cast<struct cached_trees*>(cache ? sp_map_get(cache, root) : NULL);
	pthread_mutex_unlock(&cache_lock);

	if (cached && cached->stamp == state.mtime_ns)
		return cached->found;

	found = walk(root);
	cached = SP_NEW(struct cached_trees);
	cached->stamp = state.mtime_ns;
	cached->found = found;
	pthread_mutex_lock(&cache_lock);

	if (!cache)
		cache = sp_map_new();

	sp_map_set(cache, root, cached);
	pthread_mutex_unlock(&cache_lock);

	return found;
}

/**
 * @brief Drops the cache: the next command walks every root again.
 */

void write_protection_forget(void)
{
	pthread_mutex_lock(&cache_lock);

	cache = NULL;
	pthread_mutex_unlock(&cache_lock);
}

/**
 * @brief The paths a word may name, read from each base.
 *
 * An absolute word under an alias is the host path the alias is bound from.
 *
 * @param word     Word of a command.
 * @param bases    Directories a relative word is read from.
 * @param aliases  Path inside the sandbox -> host path; NULL holds none.
 * @return The candidates, in the order of the bases.
 */

static struct sp_strv *candidates(const char *word, const struct sp_strv *bases,
				  const struct sp_map *aliases)
{
	struct sp_strv *found = sp_strv_new();
	size_t i;

	if (sp_startswith(word, "/")) {
		const char *inside;
		void *host;

		if (aliases) {
			SP_MAP_FOREACH(aliases, inside, host) {
				if (sp_streq(word, inside) ||
				    sp_startswith(word, sp_cat(sp_rstrip_chars(inside, "/"), "/", NULL))) {
					sp_strv_push(found, sp_cat(static_cast<const char*>(host), word + strlen(inside), NULL));

					return found;
				}
			}
		}

		sp_strv_push(found, word);

		return found;
	}

	for (i = 0; bases && i < bases->len; i++)
		sp_strv_push(found, sp_path_join(bases->items[i], word, NULL));

	return found;
}

/**
 * @brief A path resolved, or the path as given when it cannot be.
 *
 * @param path  Path to resolve.
 * @return The canonical path.
 */

static const char *resolved(const char *path)
{
	const char *real = sp_path_realpath(path);

	if (!real) {
		sp_err_clear();

		return path;
	}

	return real;
}

/**
 * @brief The directory `cd word` enters from a directory, canonical.
 *
 * @param directory  Where the command stands.
 * @param word       Operand of the cd.
 * @param roots      The workspace's roots.
 * @param aliases    Path inside the sandbox -> host path; NULL holds none.
 * @return The directory; "" when it cannot be followed or may not be: a word
 *         the shell expands, a directory outside the roots, one inside git's
 *         own state.
 */

static const char *entered(const char *directory, const char *word,
			   const struct sp_strv *roots, const struct sp_map *aliases)
{
	const char *path;
	bool git;

	if (sp_empty(word) || sp_streq(word, "-") || sp_re_search_p("[$`~*?\\[\\]{}]", 0, word))
		return "";

	path = resolved(candidates(word, sp_strv_of(directory, NULL), aliases)->items[0]);

	if (!sp_fs_is_dir(path) || !*write_protection_within(path, roots))
		return "";

	git = target_policy_is_git_metadata(sp_path_join(path, "x", NULL));
	sp_err_clear();

	return git ? "" : path;
}

/**
 * @brief The git directories of the repository holding a directory.
 *
 * Its `.git` directory; or the git directory its `.git` file names, with the
 * common directory a linked worktree keeps its refs and objects in. A `.git`
 * that is a link is not followed.
 *
 * @param directory  Directory a git command runs in.
 * @param roots      The workspace's roots; the search stops at the one
 *                   holding the directory.
 * @return The git directories, possibly none.
 */

static struct sp_strv *repository(const char *directory, const struct sp_strv *roots)
{
	const char *top = write_protection_within(directory, roots);
	const char *current = directory;
	struct sp_strv *found = sp_strv_new();

	for (;;) {
		const char *dotgit = sp_path_join(current, ".git", NULL);

		if (sp_fs_is_link(dotgit))
			return found;

		if (sp_fs_is_dir(dotgit)) {
			sp_strv_push(found, resolved(dotgit));

			return found;
		}

		if (sp_fs_is_file(dotgit)) {
			const char *named = target_policy_gitdir_named_by(dotgit);
			char *common;

			if (!named)
				sp_err_clear();

			if (sp_empty(named))
				return found;

			common = sp_fs_read_text_limit(sp_path_join(named, "commondir", NULL), 4096,
						       SP_DECODE_STRICT);

			if (!common) {
				sp_err_clear();
				common = (char*)"";
			}

			common = sp_strip(sp_splitlines(common, true)->len
						  ? sp_splitlines(common, true)->items[0]
						  : "");
			sp_strv_push(found, named);

			if (*common)
				sp_strv_push(found, resolved(sp_path_join(named, common, NULL)));

			return found;
		}

		if (sp_streq(current, top) || sp_streq(current, sp_path_dirname(current)))
			return found;

		current = sp_path_dirname(current);
	}
}

/**
 * @brief The git directories the git commands of a command keep their records in.
 *
 * Each git command's repository is the one holding the directory it runs in,
 * followed through the cd and -C steps before it. Nothing when a step cannot
 * be followed, and nothing outside the roots.
 *
 * @param steps    What command_policy_git_writes() found, in order, as
 *                 struct command_policy_git_step. NULL holds no step.
 * @param roots    The workspace's roots.
 * @param cwd      Directory the command starts in, when absolute; NULL, the
 *                 default, or a relative one starts in the first root.
 * @param aliases  Path inside the sandbox -> host path it is bound from, as
 *                 `const char *`; NULL, the default, holds none.
 * @return The git directories, each once, in the order they were met.
 */

struct sp_strv *write_protection_git_dirs(const struct sp_vec *steps,
					  const struct sp_strv *roots, const char *cwd,
					  const struct sp_map *aliases)
{
	struct sp_strv *real_roots = sp_strv_new();
	struct sp_strv *found = sp_strv_new();
	const char *current;
	size_t i;
	size_t j;

	for (i = 0; roots && i < roots->len; i++)
		sp_strv_push(real_roots, resolved(roots->items[i]));

	if (!real_roots->len)
		return found;

	if (!sp_empty(cwd) && sp_startswith(cwd, "/"))
		current = resolved(candidates(cwd, NULL, aliases)->items[0]);
	else
		current = real_roots->items[0];

	if (!*write_protection_within(current, real_roots))
		return found;

	for (i = 0; steps && i < steps->len; i++) {
		const struct command_policy_git_step *step = static_cast<const struct command_policy_git_step*>(steps->items[i]);
		const char *directory = current;
		struct sp_strv *repos;

		for (j = 0; step->words && j < step->words->len; j++) {
			directory = entered(directory, step->words->items[j], real_roots, aliases);

			if (!*directory)
				return sp_strv_new();
		}

		if (sp_streq(step->kind, "cd")) {
			current = directory;
			continue;
		}

		repos = repository(directory, real_roots);

		for (j = 0; j < repos->len; j++) {
			const char *path = repos->items[j];

			if (*write_protection_within(path, real_roots) && sp_fs_is_dir(path) &&
			    !sp_strv_contains(found, path))
				sp_strv_push(found, path);
		}
	}

	return found;
}

/**
 * @brief The root among several that holds a path.
 *
 * @param path   Path to place.
 * @param roots  Candidate roots; the longest that is the path or a parent
 *               of it wins.
 * @return The root, or "" when none holds the path.
 */

const char *write_protection_within(const char *path, const struct sp_strv *roots)
{
	const char *best = "";
	size_t i;

	path = path ? path : "";

	for (i = 0; roots && i < roots->len; i++) {
		const char *root = roots->items[i];

		if ((sp_streq(path, root) ||
		     sp_startswith(path, sp_cat(sp_rstrip_chars(root, "/"), "/", NULL))) &&
		    strlen(root) > strlen(best))
			best = root;
	}

	return best;
}

/**
 * @brief The words of a text that may name a file.
 *
 * A diff's a/ and b/ names also give the name without the prefix, and a
 * dotted module name gives the file it is loaded from.
 *
 * @param text  Command or file content.
 * @return At most 2000 words, in order.
 */

static struct sp_strv *words_of(const char *text)
{
	struct sp_strv *parts = sp_re_split_p(WORD_SPLIT, 0, text ? text : "", 0);
	struct sp_strv *found = sp_strv_new();
	size_t i;

	for (i = 0; parts && i < parts->len; i++) {
		const char *word = parts->items[i];

		if (!*word || sp_cplen(word) > 4096 || !sp_re_search_p("[\\w.]", 0, word))
			continue;

		sp_strv_push(found, word);

		/* A diff names its files under a/ and b/. */

		if (sp_startswith(word, "a/") || sp_startswith(word, "b/"))
			sp_strv_push(found, word + 2);

		/* A dotted module (`-m unittest tests.test_x`) names the file it loads. */

		if (!strchr(word, '/') && strchr(word, '.') && sp_re_fullmatch_p("[\\w.]+", 0, word))
			sp_strv_push(found, sp_cat(sp_replace(word, ".", "/"), ".py", NULL));
	}

	if (found->len > MAX_WORDS)
		found->len = MAX_WORDS;

	return found;
}

/**
 * @brief Whether a word names a test runner.
 *
 * @param word  Word of a command.
 * @return true for pytest or unittest.
 */

static bool test_runner(const char *word)
{
	return sp_streq(word, "pytest") || sp_streq(word, "unittest");
}

/**
 * @brief State of the search for test modules.
 */

struct test_walk {
	struct sp_strv *found; /**< test modules found so far */
	size_t visited;        /**< directories visited */
};

/**
 * @brief Records the test modules of one directory, pruning hidden and
 *        build directories.
 *
 * @param ctx    The search.
 * @param entry  Directory visited.
 * @return 0 to go on, 1 once enough was seen.
 */

static int visit_tests(void *ctx, struct sp_walk_entry *entry)
{
	struct test_walk *search = static_cast<struct test_walk*>(ctx);
	struct sp_strv *kept = sp_strv_new();
	size_t i;

	search->visited++;

	for (i = 0; i < entry->dirnames->len; i++) {
		const char *name = entry->dirnames->items[i];

		if (!sp_startswith(name, ".") && !sp_streq(name, "build") &&
		    !sp_streq(name, "node_modules"))
			sp_strv_push(kept, name);
	}

	entry->dirnames->len = 0;

	for (i = 0; i < kept->len; i++)
		sp_strv_push(entry->dirnames, kept->items[i]);

	for (i = 0; i < entry->filenames->len; i++) {
		const char *name = entry->filenames->items[i];

		if (sp_endswith(name, ".py") &&
		    (sp_startswith(name, "test") || sp_endswith(name, "_test.py")))
			sp_strv_push(search->found, sp_path_join(entry->dirpath, name, NULL));
	}

	return search->visited > 2000 || search->found->len > MAX_SCANNED ? 1 : 0;
}

/**
 * @brief The test modules a runner discovers under a directory, bounded.
 *
 * @param directory  Where the runner looks.
 * @return At most 200 paths.
 */

static struct sp_strv *test_files(const char *directory)
{
	struct test_walk search = { .found = sp_strv_new(), .visited = 0 };

	if (sp_fs_walk_each(directory, false, visit_tests, &search) < 0)
		sp_err_clear();

	if (search.found->len > MAX_SCANNED)
		search.found->len = MAX_SCANNED;

	return search.found;
}

/**
 * @brief Where the files and directories a command names are collected.
 */

struct reach {
	const struct sp_strv *bases;  /**< directories a relative word is read from */
	const struct sp_map *aliases; /**< path inside the sandbox -> host path */
	struct sp_map *files;         /**< resolved file paths, in the order found */
	struct sp_map *directories;   /**< resolved directory paths, in the order found */
};

/**
 * @brief Records the first file or directory a word names.
 *
 * @param reach  The collection.
 * @param word   Word of a command or of a file it reads.
 * @param extra  Directory read before the bases; NULL for none.
 */

static void resolve(struct reach *reach, const char *word, const char *extra)
{
	struct sp_strv *bases = extra ? sp_strv_of(extra, NULL) : sp_strv_new();
	struct sp_strv *found;
	size_t i;

	sp_strv_extend(bases, reach->bases);
	found = candidates(word, bases, reach->aliases);

	for (i = 0; i < found->len; i++) {
		const char *candidate = found->items[i];

		if (sp_fs_is_file(candidate)) {
			sp_map_set(reach->files, resolved(candidate), (void *)(""));

			return;
		}

		if (sp_fs_is_dir(candidate)) {
			sp_map_set(reach->directories, resolved(candidate), (void *)(""));

			return;
		}
	}
}

/**
 * @brief The keys of an ordered map.
 *
 * @param map  Map.
 * @return Its keys, in order.
 */

static struct sp_strv *keys_of(const struct sp_map *map)
{
	struct sp_strv *keys = sp_strv_new();
	const char *key;
	void *value;

	SP_MAP_FOREACH(map, key, value) {
		(void)value;
		sp_strv_push(keys, key);
	}

	return keys;
}

/**
 * @brief Protected files a command may reach, as host paths under the roots.
 *
 * The ones its words name (a directory named among them stands for the file
 * of each word's basename inside it), and the ones named inside the tests a
 * runner discovers. Unless the command builds, also the ones named inside
 * the files it names, and every file refused this session. A build is spared
 * those: what it regenerates is exactly what a refusal sent the model to
 * rebuild, and its scripts name its outputs.
 *
 * @param command  Shell command text.
 * @param roots    The workspace's roots.
 * @param cwd      Directory the command runs in; NULL by default.
 * @param build    Whether the command builds; false by default.
 * @param aliases  Path inside the sandbox -> host path it is bound from, as
 *                 `const char *`; NULL, the default, holds none.
 * @return The files, resolved, each once, in the order they were found; NULL
 *         with a pending error on failure.
 * @exception IndexError when there is neither a cwd nor a root to read a
 *            relative word from.
 * @exception OSError when a named file vanishes while it is being sized.
 */

struct sp_strv *write_protection_command_files(const char *command, const struct sp_strv *roots,
					       const char *cwd, bool build,
					       const struct sp_map *aliases)
{
	struct sp_strv *all_roots = roots ? sp_strv_copy(roots) : sp_strv_new();
	struct sp_strv *bases = sp_strv_new();
	struct sp_strv *readable;
	struct sp_strv *named;
	struct sp_strv *directories;
	struct sp_strv *scanned = sp_strv_new();
	struct sp_strv *words;
	struct sp_strv *result = sp_strv_new();
	struct reach reach;
	const char *key;
	void *value;
	bool tests = false;
	size_t i;
	size_t j;

	if (!sp_empty(cwd) && sp_startswith(cwd, "/"))
		cwd = candidates(cwd, NULL, aliases)->items[0];

	if (!sp_empty(cwd))
		sp_strv_push(bases, cwd);

	words = words_of(command);

	/* `cd dir` moves where a later word is read from. */

	for (i = 0; i + 1 < words->len; i++) {
		const char *base;

		if (!sp_streq(words->items[i], "cd"))
			continue;

		if (sp_empty(cwd) && !all_roots->len)
			return static_cast<struct sp_strv*>(sp_raise(&IndexError, "list index out of range"));

		base = sp_path_join(sp_empty(cwd) ? all_roots->items[0] : cwd, words->items[i + 1],
				    NULL);

		if (sp_fs_is_dir(base))
			sp_strv_push(bases, base);
	}

	sp_strv_extend(bases, all_roots);
	reach.bases = bases;
	reach.aliases = aliases;
	reach.files = sp_map_new();
	reach.directories = sp_map_new();

	for (i = 0; i < words->len; i++)
		resolve(&reach, words->items[i], NULL);

	named = keys_of(reach.files);
	directories = keys_of(reach.directories);

	for (i = 0; i < directories->len && i < 50; i++) {
		for (j = 0; j < words->len; j++) {
			const char *candidate = sp_path_join(directories->items[i],
							     sp_path_basename(words->items[j]), NULL);

			if (sp_fs_is_file(candidate))
				sp_map_set(reach.files, resolved(candidate), (void *)(""));
		}
	}

	/* The tests a runner imports are code it runs, build or not. */

	readable = sp_strv_copy(all_roots);

	if (aliases) {
		SP_MAP_FOREACH(aliases, key, value)
			sp_strv_push(readable, static_cast<const char*>(value));
	}

	for (i = 0; i < words->len; i++)
		tests |= test_runner(words->items[i]);

	for (i = 0; i < named->len; i++) {
		const char *path = named->items[i];
		int64_t size;

		if (!*write_protection_within(path, readable))
			continue;

		if (build && !(tests && sp_endswith(path, ".py")))
			continue;

		size = sp_fs_getsize(path);

		if (size < 0 && sp_err())
			return NULL;

		if (size < SCAN_LIMIT)
			sp_strv_push(scanned, path);
	}

	if (tests) {
		struct sp_strv *where = sp_strv_slice(directories, 0, 20);

		if (!where->len) {
			if (sp_empty(cwd) && !all_roots->len)
				return static_cast<struct sp_strv*>(sp_raise(&IndexError, "list index out of range"));

			sp_strv_push(where, sp_empty(cwd) ? all_roots->items[0] : cwd);
		}

		for (i = 0; i < where->len; i++)
			sp_strv_extend(scanned, test_files(where->items[i]));
	}

	for (i = 0; i < scanned->len && i < MAX_SCANNED; i++) {
		const char *path = scanned->items[i];
		const char *text = sp_fs_read_text_limit(path, SCAN_LIMIT, SP_DECODE_REPLACE);
		struct sp_strv *found;

		if (!text) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();
			continue;
		}

		found = words_of(text);

		for (j = 0; j < found->len; j++)
			resolve(&reach, found->items[j], sp_path_dirname(path));
	}

	if (!build) {
		struct sp_strv *refused = sp_set_items(target_policy_refused_paths());

		for (i = 0; i < refused->len; i++)
			sp_map_set(reach.files, refused->items[i], (void *)(""));
	}

	SP_MAP_FOREACH(reach.files, key, value) {
		const char *refusal;

		(void)value;

		if (!*write_protection_within(key, all_roots))
			continue;

		refusal = target_policy_refusal(key, NULL, true, false);

		if (!refusal)
			return NULL;

		if (*refusal)
			sp_strv_push(result, key);
	}

	return result;
}

/**
 * @brief When SPEAR started: a file changed since is this session's work.
 *
 * @return Seconds since the epoch.
 */

double write_protection_started(void)
{
	return started_at;
}

/**
 * @brief Whether a command runs a test runner.
 *
 * @param command  Shell command text.
 * @return true when one of its words names a test runner.
 */

bool write_protection_is_test_run(const char *command)
{
	struct sp_strv *words = words_of(command);
	size_t i;

	for (i = 0; i < words->len; i++) {
		if (test_runner(words->items[i]))
			return true;
	}

	return false;
}
