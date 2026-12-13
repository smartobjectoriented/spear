/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The attach mechanism's own state, and what may change it.
 *
 * The whole <tree>.attach.* family is control-plane metadata: a command that
 * changes it is undone here, whatever wrote it. A build attaches and records;
 * after an updiff the attached tree is recorded once a clean reconstruction
 * has shown that the patch series reproduces it.
 */

#include <client/harness/attach_control.h>

#include <fcntl.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

#include <client/harness/provenance.h>
#include <client/harness/safeguards/persistence_check.h>
#include <client/harness/safeguards/target_policy.h>

#define MANIFEST ".attach.sha256"
#define OWNER ".attach.pf"
#define HUNK "^@@ -(\\d+)(?:,(\\d+))? \\+(\\d+)(?:,(\\d+))? @@"
#define SERIES_ENTRY "file://([^\\s\\\\\"']+\\.patch)"

/**
 * @brief An attached tree and the recipe that owns it.
 */

struct owner {
	const char *tree; /**< The attached tree. */
	const char *pf;   /**< The owning recipe's PF. */
};

/* The files each attach manifest lists, by tree; a NULL value for an unreadable one. */

static struct sp_map *listed_cache;

/* A repository with no rules, to read an attached tree's own ignore files alone. */

static const char *empty_git;

/*
 * What the persistence check starts from, pinned before a turn can reach it:
 * each pristine copy's digest, the project's build-output rules (struct
 * sp_strv * by project root), and the directories the pins were taken for.
 */

static struct sp_map *pins;
static struct sp_map *rules;
static struct sp_set *pin_scope;

/**
 * @brief Allocates the module's caches on first use.
 */

static void init_state(void)
{
	if (pins)
		return;

	listed_cache = sp_map_new();
	pins = sp_map_new();
	rules = sp_map_new();
}

/**
 * @brief Whether a path belongs to the <tree>.attach.* family.
 *
 * @param path  The path.
 * @return true for attach metadata.
 */

bool attach_control_is_attach_metadata(const char *path)
{
	return !sp_empty(target_policy_attach_metadata_tree(path));
}

/**
 * @brief Every directory that held attach metadata at the start.
 *
 * The only places the attach writes it.
 *
 * @return The directories.
 */

static struct sp_set *directories(void)
{
	struct sp_strv *start = provenance_start_paths();
	struct sp_set *found = sp_set_new();
	size_t i;

	for (i = 0; i < start->len; i++) {
		if (sp_contains(sp_path_basename(start->items[i]), ".attach."))
			sp_set_add(found, sp_path_dirname(start->items[i]));
	}

	return found;
}

/**
 * @brief The attach metadata files as they stand.
 *
 * Looked for in every directory that held one at the start, the only places
 * the attach writes them.
 *
 * @return A map from path to its content (struct sp_bytes *); the value is
 *         NULL for a file that could not be read.
 */

struct sp_map *attach_control_snapshot(void)
{
	struct sp_strv *where = sp_set_items(directories());
	struct sp_map *found = sp_map_new();
	size_t i, j;

	for (i = 0; i < where->len; i++) {
		struct sp_vec *entries = sp_fs_scandir(where->items[i]);

		if (!entries) {
			sp_err_clear();
			continue;
		}

		for (j = 0; j < entries->len; j++) {
			struct sp_dirent *entry = static_cast<struct sp_dirent*>(entries->items[j]);
			struct sp_bytes *content;

			if (!attach_control_is_attach_metadata(entry->path))
				continue;

			content = sp_fs_read_bytes(entry->path);

			if (!content)
				sp_err_clear();

			sp_map_set(found, entry->path, content);
		}
	}

	return found;
}

/**
 * @brief Whether two snapshot values are the same content.
 *
 * @param a  Content, or NULL for an unreadable file.
 * @param b  Another.
 * @return true when both are unreadable or hold the same bytes.
 */

static bool same_content(const struct sp_bytes *a, const struct sp_bytes *b)
{
	if (!a || !b)
		return a == b;

	return a->len == b->len && !memcmp(a->data, b->data, a->len);
}

static void put(const char *path, const struct sp_bytes *content);

/**
 * @brief Undoes what a command did to the attach state.
 *
 * A build may write the state (it attaches); no command may remove it, and
 * nothing else may write it.
 *
 * @param before  The snapshot taken before the command.
 * @param build   Whether the command was a build.
 * @return The paths the command changed and that were put back or removed.
 */

struct sp_strv *attach_control_enforce(const struct sp_map *before, bool build)
{
	struct sp_map *after = attach_control_snapshot();
	struct sp_strv *changed = sp_strv_new();
	struct sp_strv *paths = sp_map_keys(before);
	size_t i;

	for (i = 0; i < paths->len; i++) {
		const char *path = paths->items[i];
		struct sp_bytes *content = static_cast<struct sp_bytes*>(sp_map_get(before, path));

		if (!sp_map_has(after, path)) {
			sp_strv_push(changed, path);
			put(path, content);
		} else if (!same_content(static_cast<const struct sp_bytes*>(sp_map_get(after, path)), content) && !build) {
			sp_strv_push(changed, path);
			put(path, content);
		}
	}

	paths = sp_map_keys(after);

	for (i = 0; i < paths->len; i++) {
		if (sp_map_has(before, paths->items[i]) || build)
			continue;

		sp_strv_push(changed, paths->items[i]);

		if (sp_fs_remove(paths->items[i]) < 0)
			sp_err_clear();
	}

	return changed;
}

/**
 * @brief Puts a file of the attach state back as it was.
 *
 * @param path     The file.
 * @param content  Its former content; NULL when it could not be read, and
 *                 then nothing is written.
 */

static void put(const char *path, const struct sp_bytes *content)
{
	if (!content)
		return;

	if (sp_fs_write_bytes(path, content->data, content->len) < 0)
		sp_err_clear();
}

/**
 * @brief The objects of the start state that still exist.
 *
 * @return Their paths, in inventory order.
 */

struct sp_strv *attach_control_present_start_objects(void)
{
	struct sp_strv *start = provenance_start_paths();
	struct sp_strv *found = sp_strv_new();
	size_t i;

	for (i = 0; i < start->len; i++) {
		if (sp_fs_lexists(start->items[i]))
			sp_strv_push(found, start->items[i]);
	}

	return found;
}

/**
 * @brief The objects of a list that no longer exist.
 *
 * @param before  Paths that existed before a command.
 * @return Those that are gone, in the same order.
 */

struct sp_strv *attach_control_removed_by(const struct sp_strv *before)
{
	struct sp_strv *found = sp_strv_new();
	size_t i;

	for (i = 0; before && i < before->len; i++) {
		if (!sp_fs_lexists(before->items[i]))
			sp_strv_push(found, before->items[i]);
	}

	return found;
}

static const char *attached_tree(const char *path);
static struct sp_set *manifest_files(const char *tree);
static bool component_ignored(const char *tree, const char *relative);
static bool ignored(const char *path);

/**
 * @brief Whether the project marks a path as output a build may remove.
 *
 * True under build/tmp or generated/, for what version control ignores,
 * and, in an attached tree, for what the attach did not write or the
 * component's own ignore rules call generated. The result has no failure
 * value: test sp_err() after the call.
 *
 * @param path  Absolute path of the object.
 * @return true when a build owns the object.
 * @exception OSError when git cannot be run.
 * @exception CalledProcessError when the empty repository cannot be made.
 * @exception TimeoutExpired when git does not answer in time.
 */

bool attach_control_build_owned(const char *path)
{
	const char *tree;

	if (sp_re_search_p("/build/tmp/|/generated/", 0, path))
		return true;

	tree = attached_tree(path);

	/*
	 * In an attached tree the attach's own manifest names what it wrote:
	 * what it did not write, a build made. What it wrote the component's own
	 * ignore rules may still call generated. A re-attach moves the tree to
	 * .back.
	 */

	if (!sp_empty(tree)) {
		const char *relative = sp_path_relpath(path, tree);
		struct sp_set *listed;

		if (sp_fs_lexists(sp_path_join(sp_cat(tree, ".back", NULL), relative, NULL)))
			return true;

		listed = manifest_files(tree);

		if (listed && !sp_set_has(listed, relative))
			return true;

		return component_ignored(tree, relative);
	}

	return ignored(path);
}

/**
 * @brief The attached tree a path lies in.
 *
 * @param path  The path.
 * @return The nearest ancestor with an attach manifest beside it; "" for none.
 */

static const char *attached_tree(const char *path)
{
	const char *directory = sp_path_dirname(path);

	while (!sp_empty(directory) && !sp_streq(directory, sp_path_dirname(directory))) {
		if (sp_fs_is_file(sp_cat(directory, MANIFEST, NULL)))
			return directory;

		directory = sp_path_dirname(directory);
	}

	return "";
}

/**
 * @brief The files an attach manifest lists, relative to its tree.
 *
 * Read once per tree until attach_control_violations() starts over.
 *
 * @param tree  The attached tree.
 * @return The files; NULL when the manifest cannot be read.
 */

static struct sp_set *manifest_files(const char *tree)
{
	struct sp_strv *lines;
	struct sp_set *found;
	char *text;
	size_t i;

	init_state();

	if (sp_map_has(listed_cache, tree))
		return static_cast<struct sp_set*>(sp_map_get(listed_cache, tree));

	text = sp_fs_read_text_ex(sp_cat(tree, MANIFEST, NULL), SP_DECODE_REPLACE, false);

	if (!text) {
		sp_err_clear();
		sp_map_set(listed_cache, tree, NULL);

		return NULL;
	}

	lines = sp_split(text, "\n");
	found = sp_set_new();

	for (i = 0; i < lines->len; i++) {
		char *head = NULL, *tail = NULL;

		if (!sp_partition(lines->items[i], "  ", &head, &tail))
			continue;

		sp_set_add(found, sp_removeprefix(sp_rstrip_chars(tail, "\n"), "./"));
	}

	sp_map_set(listed_cache, tree, found);

	return found;
}

/**
 * @brief Whether the attached tree's own .gitignore files ignore a path.
 *
 * They are read alone: the project's rules, which ignore the whole tree, are
 * not. The result has no failure value: test sp_err() after the call.
 *
 * @param tree      The attached tree.
 * @param relative  The path, relative to the tree.
 * @return true when the component ignores it.
 * @exception OSError when git cannot be run.
 * @exception CalledProcessError when the empty repository cannot be made.
 * @exception TimeoutExpired when git does not answer in time.
 */

static bool component_ignored(const char *tree, const char *relative)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *done;

	opts.capture_output = true;

	if (!empty_git) {
		struct sp_proc_opts init = { 0 };
		const char *directory = sp_fs_mkdtemp("spear-attach-git-", NULL, NULL);

		if (!directory)
			return false;

		init.capture_output = true;
		init.check = true;

		if (!sp_proc_run(sp_strv_of("git", "init", "-q", directory, NULL), &init))
			return false;

		empty_git = sp_path_join(directory, ".git", NULL);
	}

	opts.timeout = 30;
	opts.raise_timeout = true;
	done = sp_proc_run(sp_strv_of("git", "-c", "core.excludesFile=/dev/null", "--git-dir",
				      empty_git, "--work-tree", tree, "check-ignore", "-q",
				      "--no-index", "--", relative, NULL),
			   &opts);

	return done && done->returncode == 0;
}

/**
 * @brief Whether the repository a path lies in ignores it.
 *
 * The result has no failure value: test sp_err() after the call.
 *
 * @param path  The path.
 * @return true when the nearest enclosing repository ignores it; false
 *         outside any repository.
 * @exception OSError when git cannot be run.
 * @exception TimeoutExpired when git does not answer in time.
 */

static bool ignored(const char *path)
{
	const char *directory = sp_path_dirname(path);

	while (!sp_empty(directory) && !sp_streq(directory, sp_path_dirname(directory))) {
		if (sp_fs_exists(sp_path_join(directory, ".git", NULL))) {
			struct sp_proc_opts opts = { 0 };
			struct sp_proc_result *done;

			opts.capture_output = true;
			opts.timeout = 30;
			opts.raise_timeout = true;
			done = sp_proc_run(sp_strv_of("git", "-C", directory, "check-ignore", "-q",
						      "--no-index", "--",
						      sp_path_relpath(path, directory), NULL),
					   &opts);

			return done && done->returncode == 0;
		}

		directory = sp_path_dirname(directory);
	}

	return false;
}

/**
 * @brief The removed objects no build owned; attach state is reported apart.
 *
 * @param removed  Paths a build removed from the start state.
 * @return Those that are neither attach metadata nor build output; NULL with
 *         a pending error on failure.
 * @exception OSError when git cannot be run.
 * @exception CalledProcessError when the empty repository cannot be made.
 * @exception TimeoutExpired when git does not answer in time.
 */

struct sp_strv *attach_control_violations(const struct sp_strv *removed)
{
	struct sp_strv *found = sp_strv_new();
	size_t i;

	init_state();
	sp_map_clear(listed_cache);

	for (i = 0; removed && i < removed->len; i++) {
		const char *path = removed->items[i];
		bool owned;

		if (attach_control_is_attach_metadata(path))
			continue;

		owned = attach_control_build_owned(path);

		if (sp_err())
			return NULL;

		if (!owned)
			sp_strv_push(found, path);
	}

	return found;
}

static struct sp_vec *owners(void);
static const char *project_root(const char *tree);

/**
 * @brief Every pristine copy of the attached trees' recipes.
 *
 * @return Their paths.
 */

static struct sp_strv *pristine_copies(void)
{
	struct sp_vec *found_owners = owners();
	struct sp_strv *found = sp_strv_new();
	size_t i;

	for (i = 0; i < found_owners->len; i++) {
		struct owner *owner = static_cast<struct owner*>(found_owners->items[i]);
		const char *root = project_root(owner->tree);
		struct sp_strv *copies;

		if (sp_empty(root))
			continue;

		copies = sp_glob(sp_path_join(root, "build/tmp/work", owner->pf, "*.pristine",
					      NULL),
				 false);

		if (!copies) {
			sp_err_clear();
			continue;
		}

		sp_strv_extend(found, copies);
	}

	return found;
}

/**
 * @brief The project above a tree, found by its class.
 *
 * A start state may have built nothing yet, so there is no build/tmp/work to
 * find it by.
 *
 * @param tree  The attached tree.
 * @return The project's top; "" when none is above the tree.
 */

static const char *rules_root(const char *tree)
{
	const char *directory = sp_path_dirname(tree);

	while (!sp_empty(directory) && !sp_streq(directory, sp_path_dirname(directory))) {
		if (sp_fs_is_file(sp_path_join(directory, PERSISTENCE_CHECK_CLASS, NULL)))
			return directory;

		directory = sp_path_dirname(directory);
	}

	return "";
}

/**
 * @brief The identity of a pristine copy as it stands.
 *
 * @param path  The pristine copy.
 * @return Its inode and status change time; NULL with a pending error.
 * @exception OSError when the copy cannot be examined.
 */

static struct attach_control_signature *signature(const char *path)
{
	struct attach_control_signature *found;
	struct sp_stat status;

	if (sp_fs_stat(path, &status) < 0)
		return NULL;

	found = SP_NEW(struct attach_control_signature);
	found->ino = (int64_t)status.ino;
	found->ctime_ns = status.ctime_ns;

	return found;
}

/**
 * @brief Each pristine copy as it stands, to tell what a build then changed.
 *
 * @return A map from the path of a pristine copy to its
 *         struct attach_control_signature *.
 */

struct sp_map *attach_control_pristine_state(void)
{
	struct sp_strv *copies = pristine_copies();
	struct sp_map *found = sp_map_new();
	size_t i;

	for (i = 0; i < copies->len; i++) {
		struct attach_control_signature *now = signature(copies->items[i]);

		if (!now) {
			if (!sp_err_is(&OSError))
				return found;

			sp_err_clear();
			continue;
		}

		sp_map_set(found, copies->items[i], now);
	}

	return found;
}

/**
 * @brief Pins what the persistence check starts from.
 *
 * Without a state, pins what a session finds when it first looks, and does
 * nothing once that is done. Given the state before a build, pins what that
 * build changed. A copy anything else changed or made keeps its pin or has
 * none, and fails the check.
 *
 * @param before  State from attach_control_pristine_state() taken before a
 *                build; NULL for the first look.
 */

void attach_control_pin_pristine(const struct sp_map *before)
{
	struct sp_set *now_scope = directories();
	bool first = !pin_scope || !sp_set_eq(pin_scope, now_scope);
	struct sp_map *state;
	struct sp_strv *paths;
	size_t i;

	init_state();

	if (!before && !first)
		return;

	pin_scope = now_scope;

	if (first) {
		struct sp_vec *found_owners = owners();
		struct sp_set *roots = sp_set_new();
		struct sp_strv *listed;

		sp_map_clear(pins);
		sp_map_clear(rules);

		for (i = 0; i < found_owners->len; i++)
			sp_set_add(roots, rules_root(((struct owner *)found_owners->items[i])->tree));

		sp_set_del(roots, "");
		listed = sp_set_items(roots);

		for (i = 0; i < listed->len; i++) {
			struct sp_strv *patterns = persistence_check_exclude_patterns(listed->items[i]);

			if (!patterns) {
				if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
					return;

				sp_err_clear();
				continue;
			}

			sp_map_set(rules, listed->items[i], patterns);
		}
	}

	state = attach_control_pristine_state();

	if (sp_err())
		return;

	paths = sp_map_keys(state);

	for (i = 0; i < paths->len; i++) {
		const struct attach_control_signature *now = static_cast<const struct attach_control_signature*>(sp_map_get(state, paths->items[i]));
		const struct attach_control_signature *was;
		char *digest;

		if (!first) {
			was = static_cast<const struct attach_control_signature*>(sp_map_get(before, paths->items[i]));

			if (was && was->ino == now->ino && was->ctime_ns == now->ctime_ns)
				continue;
		}

		digest = persistence_check_tree_digest(paths->items[i]);

		if (!digest) {
			if (!sp_err_is(&OSError))
				return;

			sp_err_clear();
			sp_map_del(pins, paths->items[i]);
			continue;
		}

		sp_map_set(pins, paths->items[i], digest);
	}
}

/**
 * @brief The recipes a command runs updiff on.
 *
 * Recognises "updiff.sh X" and "bitbake X -c updiff".
 *
 * @param stages  The command's stages: a vector of struct sp_strv * argv.
 * @return The recipe names, in order; an empty stage names none.
 */

struct sp_strv *attach_control_updiff_recipes(const struct sp_vec *stages)
{
	struct sp_strv *found = sp_strv_new();
	size_t i, position;

	for (i = 0; stages && i < stages->len; i++) {
		const struct sp_strv *argv = static_cast<const struct sp_strv*>(stages->items[i]);
		const char *name;

		if (!argv->len)
			continue;

		name = sp_path_basename(argv->items[0]);

		if (sp_streq(name, "updiff.sh") && argv->len > 1) {
			sp_strv_push(found, argv->items[1]);
		} else if (sp_streq(name, "bitbake") &&
			   (sp_strv_contains(argv, "updiff") || sp_strv_contains(argv, "do_updiff"))) {
			ssize_t index = sp_strv_index(argv, "-c");

			for (position = 1; position < argv->len; position++) {
				if (!sp_startswith(argv->items[position], "-") &&
				    (ssize_t)position != index + 1)
					sp_strv_push(found, argv->items[position]);
			}
		}
	}

	return found;
}

/**
 * @brief Every attached tree with an owner beside it.
 *
 * An owner file that cannot be read, or is not UTF-8, is passed over.
 *
 * @return A vector of struct owner *.
 */

static struct sp_vec *owners(void)
{
	struct sp_strv *where = sp_set_items(directories());
	struct sp_vec *found = sp_vec_new();
	size_t i, j;

	for (i = 0; i < where->len; i++) {
		struct sp_vec *entries = sp_fs_scandir(where->items[i]);

		if (!entries) {
			sp_err_clear();
			continue;
		}

		for (j = 0; j < entries->len; j++) {
			struct sp_dirent *entry = static_cast<struct sp_dirent*>(entries->items[j]);
			struct owner *owner;
			const char *tree;
			char *text;

			if (!sp_endswith(entry->name, OWNER))
				continue;

			tree = sp_slice(entry->path, 0, (int64_t)(strlen(entry->path) - strlen(OWNER)));

			if (!sp_fs_is_dir(tree))
				continue;

			text = sp_fs_read_text(entry->path);

			if (!text) {
				sp_err_clear();
				continue;
			}

			owner = SP_NEW(struct owner);
			owner->tree = tree;
			owner->pf = sp_strip(text);
			sp_vec_push(found, owner);
		}
	}

	return found;
}

static const char *series_problem(const char *root, const char *pf);
static struct persistence_check_verification *verify(const char *root, const char *tree,
						      const char *pf);
static int write_manifest(const char *tree);

/**
 * @brief Builds the outcome of a refresh.
 *
 * @param written  Manifest written, or "".
 * @param why      Why none was, or "".
 * @param check    The check, or NULL.
 * @return The outcome.
 */

static struct attach_control_refresh_result *
outcome(const char *written, const char *why, struct persistence_check_verification *check)
{
	struct attach_control_refresh_result *result =
		SP_NEW(struct attach_control_refresh_result);

	result->written = written;
	result->why = why;
	result->check = check;

	return result;
}

/**
 * @brief Records the attached tree after a verified updiff of a recipe.
 *
 * The check runs only when the updiff log shows a capture made by this
 * command, and the manifest is written only when the check verifies that
 * the patch series reproduces the tree.
 *
 * @param recipe   Recipe the updiff ran on.
 * @param started  Time the command started, from attach_control_now().
 * @return The outcome; NULL with a pending error on failure.
 * @exception OSError when the series, the tree or the manifest cannot be read
 *            or written during the check.
 */

struct attach_control_refresh_result *attach_control_refresh(const char *recipe, double started)
{
	struct sp_vec *found_owners = owners();
	struct sp_vec *matching = sp_vec_new();
	const struct owner *owner;
	struct persistence_check_verification *check;
	const char *root, *log, *problem;
	char *text;
	double mtime;
	size_t i;

	for (i = 0; i < found_owners->len; i++) {
		owner = static_cast<const struct owner*>(found_owners->items[i]);

		if (sp_streq(owner->pf, recipe) ||
		    sp_startswith(owner->pf, sp_cat(recipe, "-", NULL)))
			sp_vec_push(matching, (void *)owner);
	}

	if (matching->len != 1)
		return outcome("", sp_fmt("%zu attached trees belong to %s", matching->len, recipe),
			       NULL);

	owner = static_cast<const struct owner*>(matching->items[0]);
	root = project_root(owner->tree);

	if (sp_empty(root))
		return outcome("", sp_fmt("no project build directory above %s", owner->tree),
			       NULL);

	log = sp_path_join(root, "build/tmp/work", owner->pf, "temp/log.do_updiff", NULL);
	mtime = sp_fs_getmtime(log);

	if (sp_err()) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return outcome("", "no updiff log", NULL);
	}

	if (mtime < started)
		return outcome("", "updiff did not run in this command", NULL);

	text = sp_fs_read_text_ex(log, SP_DECODE_REPLACE, false);

	if (!text) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return outcome("", "no updiff log", NULL);
	}

	if (sp_re_search_p("^ERROR:", SP_RE_M, text))
		return outcome("", "updiff reported an error", NULL);

	problem = series_problem(root, owner->pf);

	if (!problem)
		return NULL;

	if (!sp_empty(problem))
		return outcome("", problem, NULL);

	check = verify(root, owner->tree, owner->pf);

	if (!check)
		return NULL;

	if (!check->verified)
		return outcome("", check->reason, check);

	if (write_manifest(owner->tree) < 0)
		return NULL;

	return outcome(sp_cat(owner->tree, MANIFEST, NULL), "", check);
}

static struct sp_strv *series(const char *root, const char *pf, const char **patch_dir);

/**
 * @brief Checks that the patch series of a recipe reproduces its attached tree.
 *
 * @param root  The project's top.
 * @param tree  The attached tree.
 * @param pf    The owning recipe's PF.
 * @return The check; NULL with a pending error.
 * @exception IndexError when the recipe has no patch set.
 * @exception OSError when its series file cannot be read.
 */

static struct persistence_check_verification *verify(const char *root, const char *tree,
						      const char *pf)
{
	struct sp_strv *copies, *listed;
	const char *patch_dir = NULL;

	provenance_ready();

	if (!sp_fs_is_file(sp_cat(tree, MANIFEST, NULL)))
		return persistence_check_verification_new(
			false, sp_fmt("no attach manifest beside %s", sp_path_basename(tree)));

	copies = sp_glob(sp_path_join(root, "build/tmp/work", pf, "*.pristine", NULL), false);

	if (!copies)
		return NULL;

	if (copies->len != 1)
		return persistence_check_verification_new(
			false, sp_fmt("%zu pristine copies for %s", copies->len, pf));

	if (!sp_map_has(pins, copies->items[0]))
		return persistence_check_verification_new(
			false, sp_fmt("the pristine copy of %s was never pinned", pf));

	if (!sp_map_has(rules, root))
		return persistence_check_verification_new(
			false, "the project's build-output rules were not readable");

	listed = series(root, pf, &patch_dir);

	if (!listed)
		return NULL;

	return persistence_check_verify(tree, copies->items[0], static_cast<const char*>(sp_map_get(pins, copies->items[0])),
					static_cast<const struct sp_strv*>(sp_map_get(rules, root)), patch_dir, listed,
					PERSISTENCE_CHECK_TIMEOUT_SECONDS);
}

/**
 * @brief The project whose build directory lies above a tree.
 *
 * @param tree  The attached tree.
 * @return The nearest ancestor holding build/tmp/work; "" for none.
 */

static const char *project_root(const char *tree)
{
	const char *directory = sp_path_dirname(tree);

	while (!sp_empty(directory) && !sp_streq(directory, sp_path_dirname(directory))) {
		if (sp_fs_is_dir(sp_path_join(directory, "build/tmp/work", NULL)))
			return directory;

		directory = sp_path_dirname(directory);
	}

	return "";
}

/**
 * @brief The patch sets of a recipe in the project's layers.
 *
 * @param root  The project's top.
 * @param pf    The recipe's PF.
 * @return Their directories; NULL with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived.
 */

static struct sp_strv *patchsets(const char *root, const char *pf)
{
	return sp_glob(sp_path_join(root, "build", "*", "recipes-*", "*", "files",
				    sp_fmt("0001-%s", pf), NULL),
		       false);
}

/**
 * @brief The patch directory of a recipe and the patches its series lists.
 *
 * @param root       The project's top.
 * @param pf         The recipe's PF.
 * @param patch_dir  Receives the patch directory.
 * @return The patch file names, in order; NULL with a pending error.
 * @exception IndexError when the recipe has no patch set.
 * @exception OSError when the series file cannot be read.
 */

static struct sp_strv *series(const char *root, const char *pf, const char **patch_dir)
{
	struct sp_strv *found = patchsets(root, pf);
	char *text;

	if (!found)
		return NULL;

	if (!found->len)
		return static_cast<struct sp_strv*>(sp_raise(&IndexError, "list index out of range"));

	*patch_dir = found->items[0];
	text = sp_fs_read_text_ex(sp_cat(*patch_dir, "-patches.inc", NULL), SP_DECODE_REPLACE,
				  false);

	if (!text)
		return NULL;

	return sp_re_findall_p(SERIES_ENTRY, 0, text);
}

static const char *patch_problem(const char *text);

/**
 * @brief Why the patch series of a recipe is not one the attach can apply.
 *
 * @param root  The project's top.
 * @param pf    The recipe's PF.
 * @return The reason; "" when the series is usable; NULL with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived.
 */

static const char *series_problem(const char *root, const char *pf)
{
	struct sp_strv *found = patchsets(root, pf);
	struct sp_strv *names;
	char *text;
	size_t i;

	if (!found)
		return NULL;

	if (found->len != 1)
		return sp_fmt("%zu patch sets for %s", found->len, pf);

	text = sp_fs_read_text_ex(sp_cat(found->items[0], "-patches.inc", NULL),
				  SP_DECODE_REPLACE, false);

	if (!text) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return sp_fmt("no series file for %s", pf);
	}

	/*
	 * A parameter (;striplevel=, ;patchdir=) changes how a patch applies, and
	 * the check applies every patch alike.
	 */

	if (sp_re_search_p("\\.patch;", 0, text))
		return sp_fmt("the series of %s carries patch parameters", pf);

	names = sp_re_findall_p(SERIES_ENTRY, 0, text);

	for (i = 0; i < names->len; i++) {
		const char *path = sp_path_join(found->items[0], names->items[i], NULL);
		const char *problem;
		char *patch = sp_fs_read_text_ex(path, SP_DECODE_REPLACE, false);

		if (!patch) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();

			return sp_fmt("%s is listed but missing", names->items[i]);
		}

		problem = patch_problem(patch);

		if (!sp_empty(problem))
			return sp_fmt("%s: %s", names->items[i], problem);
	}

	return "";
}

/**
 * @brief A hunk whose lines disagree with its header, or no hunk at all.
 *
 * @param text  The patch.
 * @return The problem; "" for a well-formed patch.
 */

static const char *patch_problem(const char *text)
{
	struct sp_strv *lines = sp_split(text, "\n");
	int64_t hunks = 0;
	size_t index = 0;

	while (index < lines->len) {
		struct sp_match *found = sp_re_match_p(HUNK, 0, lines->items[index]);
		const char *count;
		int64_t old = 1, new_ = 1;

		index++;

		if (!found)
			continue;

		hunks++;
		count = sp_match_group(found, 2);

		if (count)
			sp_parse_int(count, &old);

		count = sp_match_group(found, 4);

		if (count)
			sp_parse_int(count, &new_);

		while ((old > 0 || new_ > 0) && index < lines->len) {
			const char *line = lines->items[index];

			index++;

			if (sp_startswith(line, "\\"))
				continue;

			if (sp_startswith(line, " ") || !*line) {
				old--;
				new_--;
			} else if (sp_startswith(line, "-")) {
				old--;
			} else if (sp_startswith(line, "+")) {
				new_--;
			} else {
				return sp_fmt("hunk %lld ends early", (long long)hunks);
			}
		}

		if (old || new_)
			return sp_fmt("hunk %lld disagrees with its header", (long long)hunks);
	}

	return hunks ? "" : "no hunk";
}

/**
 * @brief The SHA-256 of a file's content, read in blocks.
 *
 * @param path  The file.
 * @return The hexadecimal digest; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

static char *file_digest(const char *path)
{
	struct sp_hash *digest = sp_hash_new(SP_HASH_SHA256);
	char *block = static_cast<char*>(sp_alloc_atomic(1 << 20));
	int fd = sp_fd_open(path, O_RDONLY, 0);

	if (fd < 0)
		return NULL;

	for (;;) {
		ssize_t got = sp_fd_read(fd, block, 1 << 20);

		if (got < 0) {
			sp_fd_close(fd);

			return NULL;
		}

		if (!got)
			break;

		sp_hash_update(digest, block, (size_t)got);
	}

	sp_fd_close(fd);

	return sp_hash_hexdigest(digest);
}

/**
 * @brief Writes the manifest the attach task writes.
 *
 * Every regular file under the tree, .pc and patches pruned, sorted
 * bytewise, as `sha256  ./path` lines.
 *
 * @param tree  The attached tree.
 * @return 0; -1 with a pending error.
 * @exception OSError when a file cannot be read or the manifest written.
 */

static int write_manifest(const char *tree)
{
	struct sp_set *pruned = sp_set_of(".pc", "patches", NULL);
	struct sp_strv *files = sp_strv_new();
	struct sp_buf *lines = sp_buf_new();
	struct sp_vec *walked = sp_fs_walk_skip(tree, false, pruned);
	size_t i, j;

	if (!walked)
		return -1;

	for (i = 0; i < walked->len; i++) {
		struct sp_walk_entry *entry = static_cast<struct sp_walk_entry*>(walked->items[i]);

		for (j = 0; j < entry->filenames->len; j++) {
			const char *name = entry->filenames->items[j];
			const char *path = sp_path_join(entry->dirpath, name, NULL);

			if (!sp_set_has(pruned, name) && sp_fs_is_file(path) && !sp_fs_is_link(path))
				sp_strv_push(files, sp_cat("./", sp_path_relpath(path, tree), NULL));
		}
	}

	sp_strv_sort(files);

	for (i = 0; i < files->len; i++) {
		char *digest = file_digest(sp_path_join(tree, files->items[i], NULL));

		if (!digest)
			return -1;

		sp_buf_addf(lines, "%s  %s\n", digest, files->items[i]);
	}

	return sp_fs_write_text(sp_cat(tree, MANIFEST, NULL), sp_buf_str(lines));
}

/**
 * @brief The current time, as attach_control_refresh() compares it.
 *
 * @return Seconds since the epoch.
 */

double attach_control_now(void)
{
	return sp_time_now();
}
