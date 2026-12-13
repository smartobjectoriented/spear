/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which objects of the workspace this session created.
 *
 * The inventory of the declared trees is taken when a session binds its
 * workspace: every path present then, and every (device, inode). An object
 * is session-created when neither its path nor its inode was in it.
 */

#include <client/harness/provenance.h>

#include <common/sp_fs.h>
#include <common/sp_thread.h>

#include <client/harness/safeguards/target_policy.h>

/*
 * A walk of a whole build tree is a few hundred thousand entries; past this
 * the root is left out of the inventory and nothing in it counts as created.
 */

#define MAX_ENTRIES 2000000
#define MAX_REMOVED 200000

static struct sp_set *paths;
static struct sp_set *inodes;

/* The start objects by name, for what a build removed. */

static struct sp_strv *names;

/*
 * The roots last asked for, so that a rebind of the same workspace keeps its
 * inventory, and the ones whose walk completed: only those hold created
 * objects.
 */

static struct sp_strv *asked;
static struct sp_strv *complete;

/*
 * The walk in progress. Every registered corpus is a declared tree, and
 * their walk takes long enough to hold the prompt back, so a session runs it
 * beside its startup.
 */

static struct sp_thread *pending;

/**
 * @brief What one walk found under a root.
 */

struct walk_found {
	struct sp_set *paths;
	struct sp_set *inodes;
	struct sp_strv *names;
};

/**
 * @brief What a background capture runs.
 */

struct capture_job {
	struct sp_strv *roots;
	provenance_then_fn then;
	void *ctx;
};

/**
 * @brief What the walk of a directory to delete carries from one visit to the next.
 */

struct removal_walk {
	const char *where;
	const char *label;
	int64_t count;
	const char *refusal;
};

static void inventory(const struct sp_strv *roots);
static const char *inside(const char *path);
static const char *link_refusal(const char *path, const char *label);

/**
 * @brief Allocates the inventory on first use.
 */

static void init_state(void)
{
	if (paths)
		return;

	paths = sp_set_new();
	inodes = sp_set_new();
	names = sp_strv_new();
	asked = sp_strv_new();
	complete = sp_strv_new();
}

/**
 * @brief Waits for the start inventory, and for what was run after it.
 */

void provenance_ready(void)
{
	if (pending && pending != sp_thread_current()) {
		sp_thread_join_timeout(pending, SP_NO_TIMEOUT);
		pending = NULL;
	}
}

/**
 * @brief The key a path is inventoried under.
 *
 * @param path  The path.
 * @return The key.
 */

static const char *key(const char *path)
{
	return path;
}

/**
 * @brief The key a (device, inode) pair is inventoried under.
 *
 * @param status  Status of the object.
 * @return The key.
 */

static const char *inode_key(const struct sp_stat *status)
{
	return sp_fmt("%llu:%llu", (unsigned long long)status->dev,
		      (unsigned long long)status->ino);
}

/**
 * @brief A path with its directories resolved and its last component as named.
 *
 * A link is judged as the link, as rm and delete_file remove the link.
 *
 * @param path  The path.
 * @return The path to judge; NULL with a pending error on failure.
 * @exception OSError when the current directory cannot be read.
 */

static const char *where_of(const char *path)
{
	const char *absolute;
	const char *parent;

	absolute = sp_path_abspath(path);

	if (!absolute)
		return NULL;

	absolute = sp_rstrip_chars(absolute, "/");

	if (sp_empty(absolute))
		absolute = "/";

	parent = sp_path_realpath(sp_path_dirname(absolute));

	if (!parent)
		return NULL;

	return sp_path_join(parent, sp_path_basename(absolute), NULL);
}

/**
 * @brief The path keys, inodes and names of everything under a root.
 *
 * @param root  Root of the walk.
 * @return What was found; NULL past the bound.
 */

static struct walk_found *walk(const char *root)
{
	struct walk_found *found = SP_NEW(struct walk_found);
	struct sp_strv *todo = sp_strv_of(root, NULL);
	int64_t count = 0;

	found->paths = sp_set_of(key(root), NULL);
	found->inodes = sp_set_new();
	found->names = sp_strv_new();

	while (todo->len) {
		struct sp_vec *entries = sp_fs_scandir(sp_strv_pop(todo, -1));
		size_t i;

		if (!entries) {
			sp_err_clear();
			continue;
		}

		for (i = 0; i < entries->len; i++) {
			struct sp_dirent *entry = static_cast<struct sp_dirent*>(entries->items[i]);
			struct sp_stat status;

			count++;

			if (count > MAX_ENTRIES)
				return NULL;

			sp_set_add(found->paths, key(entry->path));
			sp_strv_push(found->names, entry->path);

			if (sp_dirent_stat(entry, false, &status) < 0) {
				sp_err_clear();
				continue;
			}

			sp_set_add(found->inodes, inode_key(&status));

			if (sp_dirent_is_dir(entry, false))
				sp_strv_push(todo, entry->path);
		}
	}

	return found;
}

/**
 * @brief Takes the inventory, then runs what was asked after it.
 *
 * @param ctx  The struct capture_job.
 */

static void run(void *ctx)
{
	struct capture_job *job = static_cast<struct capture_job*>(ctx);

	inventory(job->roots);

	if (job->then)
		job->then(job->ctx);
}

/**
 * @brief Takes the start inventory of the declared trees, once per set of roots.
 *
 * In the background, readers of the inventory wait for it and for `then`,
 * which runs after it on the same thread. An object made while the walk
 * runs may be taken for one of the start: refused to the session's cleanup,
 * never handed to it.
 *
 * @param roots       The declared trees.
 * @param background  Walk on a separate thread instead of before returning.
 * @param then        Called after the inventory; NULL for nothing.
 * @param ctx         Context passed to then.
 */

void provenance_capture(const struct sp_strv *roots, bool background, provenance_then_fn then,
			void *ctx)
{
	struct sp_strv *resolved = sp_strv_new();
	struct capture_job *job;
	size_t i;

	init_state();

	for (i = 0; roots && i < roots->len; i++) {
		const char *real = sp_path_realpath(roots->items[i]);

		if (!real) {
			sp_err_clear();
			real = roots->items[i];
		}

		sp_strv_push(resolved, real);
	}

	sp_strv_sort(resolved);

	if (sp_strv_eq(resolved, asked))
		return;

	provenance_ready();
	asked = resolved;

	job = SP_NEW(struct capture_job);
	job->roots = resolved;
	job->then = then;
	job->ctx = ctx;

	if (!background) {
		run(job);

		return;
	}

	/* Recorded before it starts: what runs after the walk reads the inventory. */

	pending = sp_thread_new(run, job, "provenance-inventory", true);

	if (!pending || sp_thread_start(pending) < 0) {
		pending = NULL;
		sp_err_clear();
		run(job);
	}
}

/**
 * @brief Replaces the inventory by the one of the given roots.
 *
 * @param roots  Resolved roots, sorted.
 */

static void inventory(const struct sp_strv *roots)
{
	struct sp_strv *done = sp_strv_new();
	size_t i, j;

	sp_map_clear(&paths->map);
	sp_map_clear(&inodes->map);
	sp_strv_clear(names);

	for (i = 0; i < roots->len; i++) {
		const char *root = roots->items[i];
		struct walk_found *found;
		bool inside = false;

		/* Under a root already walked in full: its objects are in already. */

		for (j = 0; j < done->len && !inside; j++)
			inside = sp_startswith(root, sp_cat(done->items[j], "/", NULL));

		if (inside) {
			sp_strv_push(done, root);
			continue;
		}

		found = walk(root);

		if (found) {
			sp_set_update(paths, found->paths);
			sp_set_update(inodes, found->inodes);
			sp_strv_extend(names, found->names);
			sp_strv_push(done, root);
		}
	}

	complete = done;
}

/**
 * @brief Starts over: no inventory, nothing counts as created.
 */

void provenance_forget(void)
{
	init_state();
	provenance_ready();

	sp_map_clear(&paths->map);
	sp_map_clear(&inodes->map);
	sp_strv_clear(names);
	asked = sp_strv_new();
	complete = sp_strv_new();
}

/**
 * @brief Every object of the inventoried trees at the start, by name.
 *
 * @return The paths, in walk order; owned by the inventory, not to be modified.
 */

struct sp_strv *provenance_start_paths(void)
{
	init_state();
	provenance_ready();

	return names;
}

/**
 * @brief Whether a path lies in a tree whose start state was inventoried.
 *
 * @param path  The path.
 * @return true when the start state around the path is known.
 */

bool provenance_known(const char *path)
{
	const char *where = where_of(path);

	if (!where)
		return false;

	return !sp_empty(inside(where));
}

/**
 * @brief The inventoried root a resolved path lies in.
 *
 * @param path  Path from where_of().
 * @return The root; "" when the path is in no inventoried tree.
 */

static const char *inside(const char *path)
{
	size_t i;

	init_state();
	provenance_ready();

	for (i = 0; i < complete->len; i++) {
		const char *root = complete->items[i];

		if (sp_streq(path, root) || sp_startswith(path, sp_cat(root, "/", NULL)))
			return root;
	}

	return "";
}

/**
 * @brief Whether the object at a path was created in this session.
 *
 * A link is judged as the link, not as what it points at.
 *
 * @param path  The path.
 * @return true when neither the path nor its inode was in the start inventory.
 */

bool provenance_created(const char *path)
{
	const char *where = where_of(path);
	const char *root;
	struct sp_stat status;

	if (!where)
		return false;

	root = inside(where);

	if (sp_empty(root) || sp_streq(where, root))
		return false;

	if (sp_fs_lstat(where, &status) < 0) {
		sp_err_clear();

		return false;
	}

	return !sp_set_has(paths, key(where)) && !sp_set_has(inodes, inode_key(&status));
}

/**
 * @brief Whether a path is a file of the start state.
 *
 * Inventoried, present, not a directory and not this session's: its changes
 * go through the checkpointed tools.
 *
 * @param path  The path.
 * @return true for a start-state file.
 */

bool provenance_start_state_file(const char *path)
{
	const char *where = where_of(path);

	if (!where)
		return false;

	if (sp_empty(inside(where)) || !sp_fs_lexists(where) || sp_fs_is_dir(where))
		return false;

	return !provenance_created(where);
}

/**
 * @brief What no provenance makes deletable.
 *
 * @param path  Resolved path of the object.
 * @return "git metadata", "a snapshot copy" or "control-plane metadata"; ""
 *         when the object is not protected.
 */

static const char *protected_as(const char *path)
{
	bool directory = sp_fs_is_dir(path) && !sp_fs_is_link(path);

	if (target_policy_is_git_metadata(path))
		return "git metadata";

	if (target_policy_is_snapshot(sp_cat(path, directory ? "/" : "", NULL)))
		return "a snapshot copy";

	if (!sp_empty(target_policy_fingerprinted_tree(path)))
		return "control-plane metadata";

	return "";
}

/**
 * @brief Judges the objects of one directory of a tree to delete.
 *
 * @param ctx    The struct removal_walk.
 * @param entry  Directory being visited.
 * @return 0 to go on, 1 once a refusal is found.
 */

static int removal_visit(void *ctx, struct sp_walk_entry *entry)
{
	struct removal_walk *state = static_cast<struct removal_walk*>(ctx);
	struct sp_strv *listed = sp_strv_copy(entry->dirnames);
	size_t i;

	sp_strv_extend(listed, entry->filenames);

	for (i = 0; i < listed->len; i++) {
		const char *item = sp_path_join(entry->dirpath, listed->items[i], NULL);
		const char *relative = sp_path_join(state->label,
						    sp_path_relpath(item, state->where), NULL);
		const char *found;

		state->count++;

		if (state->count > MAX_REMOVED) {
			state->refusal = sp_fmt("%s holds more than %d objects: delete it in parts",
						state->label, MAX_REMOVED);

			return 1;
		}

		found = protected_as(item);

		if (!sp_empty(found)) {
			state->refusal = sp_fmt("%s is %s", relative, found);

			return 1;
		}

		if (!provenance_created(item)) {
			state->refusal = sp_fmt("%s existed when the session started, so %s is "
						"not the session's to delete",
						relative, state->label);

			return 1;
		}

		found = sp_fs_is_link(item) ? link_refusal(item, relative) : "";

		if (!sp_empty(found)) {
			state->refusal = found;

			return 1;
		}
	}

	return 0;
}

/**
 * @brief Why the session may not delete a path as cleanup.
 *
 * A file or link must have been created in this session and not be
 * protected (git state, a snapshot copy, a guard's fingerprint). A
 * directory must be so itself and for every object under it, links judged
 * as links and refused when they point at anything the session did not
 * create.
 *
 * @param path   The path to delete.
 * @param label  How to name the path in the answer; NULL or "" uses the path.
 * @return The reason for the refusal; "" when the session may delete it.
 */

const char *provenance_removal_refusal(const char *path, const char *label)
{
	const char *where = where_of(path);
	struct removal_walk walked = { 0 };
	const char *found;

	if (sp_empty(label))
		label = path;

	if (!where) {
		sp_err_clear();

		return sp_fmt("%s does not exist", label);
	}

	if (!sp_fs_lexists(where))
		return sp_fmt("%s does not exist", label);

	if (sp_empty(inside(where)))
		return sp_fmt("%s is outside the trees whose start state is known", label);

	found = protected_as(where);

	if (!sp_empty(found))
		return sp_fmt("%s is %s", label, found);

	if (!provenance_created(where))
		return sp_fmt("%s existed when the session started, so it is not the session's "
			      "to delete",
			      label);

	if (sp_fs_is_link(where) || !sp_fs_is_dir(where))
		return link_refusal(where, label);

	walked.where = where;
	walked.label = label;
	walked.refusal = "";

	/* An interrupted walk proves nothing: the deletion stays refused. */

	if (sp_fs_walk_each(where, false, removal_visit, &walked) < 0)
		return sp_fmt("%s could not be examined", label);

	return walked.refusal;
}

/**
 * @brief Why a link may not be deleted for what it points at.
 *
 * @param path   Resolved path of the object.
 * @param label  How to name it in the answer.
 * @return The refusal; "" when the object is no link, or points at nothing
 *         the session did not create.
 */

static const char *link_refusal(const char *path, const char *label)
{
	const char *target;

	if (!sp_fs_is_link(path))
		return "";

	target = sp_path_realpath(path);

	if (!target) {
		sp_err_clear();

		return "";
	}

	if (sp_fs_lexists(target) && !provenance_created(target))
		return sp_fmt("%s is a link to %s, which the session did not create", label,
			      target);

	return "";
}
