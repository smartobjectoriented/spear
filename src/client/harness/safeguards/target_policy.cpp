/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which files no mutation may touch, whatever tool attempts it.
 *
 * A refusal attaches to the target, not to the tool: every mutation path asks
 * here, about the path as written and about the file it actually reaches.
 * A repository's own state is a target too, and so is the control-plane
 * metadata a guard reads to decide whether a tree can be trusted.
 */

#include <pthread.h>

#include <client/harness/provenance.h>
#include <client/harness/safeguards/target_policy.h>
#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#define GENERATED_PATH "/generated/|/build/tmp/"

/*
 * A directory named as a copy is one wherever it sits. ".0" names a version
 * as often as a copy (zynq-rev1.0, linux-6.0), so it counts only beside the
 * live tree it copies (rootfs.0 next to rootfs). A component's name never
 * decides: an attached u-boot/ or a recipes-qemu/qemu/ layer is the
 * project's source.
 */

#define COPY_SUFFIX ".0"
#define GENERATED_MARK \
	"DO NOT (?:MODIFY|EDIT)|auto(?:matically)?[ -]?generated|@generated"

/*
 * A generator says so in a comment at the top of what it writes. The same
 * words in prose are not that: a Kconfig file may mention "auto-generated"
 * in the help text of its first option.
 */

#define COMMENT_LINE "\\s*(?:#|//|/\\*|\\*|;|--|%|<!--|\"\"\"|'''|dnl\\b)"
#define MARKER_LINES 10

/*
 * A saved Kconfig configuration is the source a .config is made from, even
 * though it is written with the same "Automatically generated file; DO NOT
 * EDIT." header.
 */

#define SAVED_CONFIG "(?:^|_)defconfig$"

#define GENERATED " is a generated file — change its source"

static const char *const snapshot_suffixes[] = { ".back", ".pristine" };

/*
 * Control-plane metadata: what a guard reads to decide whether a tree can be
 * trusted. A tree's fingerprint sits beside the directory it describes and
 * is named after it. Edited or deleted by hand, it makes the guard vouch for
 * a tree it never checked; only the operation that owns it, a build, writes
 * it.
 */

static const char *const fingerprint_suffixes[] = {
	"sha1", "sha256", "sha512", "md5", "fingerprint", "stamp", "manifest",
};

/*
 * Every file a refusal named in this session. The sandbox binds them back
 * read-only under a command that is not a build.
 */

static pthread_mutex_t refused_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sp_set *refused;

static char *normal(const char *path);
static const char *judge(const char *path, const char *label, bool follow);

/**
 * @brief Whether a line starts with one of two prefixes.
 *
 * @param line  Line to test.
 * @param a     First prefix.
 * @param b     Second prefix.
 * @return true when it starts with either.
 */

static bool starts_with_either(const char *line, const char *a, const char *b)
{
	return sp_startswith(line, a) || sp_startswith(line, b);
}

/**
 * @brief Whether a file's opening says the file is generated.
 *
 * Only a comment line among the first ten counts. In a unified diff the
 * lines of the patched file are set aside first: a marker among them belongs
 * to that file, not to the patch.
 *
 * @param head  The first characters of the file.
 * @return true when a generator's marker opens the file.
 */

bool target_policy_says_generated(const char *head)
{
	struct sp_strv *lines;
	size_t i;

	head = head ? head : "";

	if (sp_re_search_p("^\\+\\+\\+ ", SP_RE_M, head) && sp_re_search_p("^@@ ", SP_RE_M, head)) {
		struct sp_strv *kept = sp_strv_new();

		lines = sp_splitlines(head, false);

		for (i = 0; i < lines->len; i++) {
			const char *line = lines->items[i];

			if (starts_with_either(line, "--- ", "+++ ") ||
			    !(line[0] == '+' || line[0] == '-' || line[0] == ' '))
				sp_strv_push(kept, line);
		}

		head = sp_join("\n", kept);
	}

	lines = sp_splitlines(head, false);

	for (i = 0; i < lines->len && i < MARKER_LINES; i++) {
		const char *line = lines->items[i];

		if (sp_re_match_p(COMMENT_LINE, 0, line) &&
		    sp_re_search_p(GENERATED_MARK, SP_RE_I, line))
			return true;
	}

	return false;
}

/**
 * @brief Whether a path lies in a snapshot copy, never written by a turn.
 *
 * A directory ending in ".back" or ".pristine" is one wherever it sits; one
 * ending in ".0" only beside the live directory it copies. Anything under
 * "/build/tmp/" is one too. A trailing slash makes the last component a
 * directory.
 *
 * @param path  Path to judge, as written.
 * @return true when a component of the path names a snapshot copy.
 */

bool target_policy_is_snapshot(const char *path)
{
	struct sp_strv *parts;
	size_t count;
	size_t i;
	size_t j;

	path = path ? path : "";

	if (sp_contains(path, "/build/tmp/"))
		return true;

	parts = sp_split(path, "/");
	count = sp_endswith(path, "/") ? parts->len : parts->len - 1;

	for (i = 0; i < count; i++) {
		const char *part = parts->items[i];

		for (j = 0; j < SP_ARRAY_LEN(snapshot_suffixes); j++) {
			if (sp_endswith(part, snapshot_suffixes[j]))
				return true;
		}

		if (sp_endswith(part, COPY_SUFFIX) && strlen(part) > strlen(COPY_SUFFIX)) {
			struct sp_strv *beside = sp_strv_slice(parts, 0, (int64_t)i);

			sp_strv_push(beside, sp_strndup(part, strlen(part) - strlen(COPY_SUFFIX)));

			if (sp_fs_is_dir(sp_join("/", beside)))
				return true;
		}
	}

	return false;
}

/**
 * @brief The attached tree whose attach metadata a path is.
 *
 * The attach mechanism keeps its state beside the tree it attached, as
 * `<tree>.attach.<anything>`, and only beside a directory of that name.
 *
 * @param path  Path to judge; trailing slashes are ignored.
 * @return The tree's path, or "" when the path is no attach metadata.
 */

const char *target_policy_attach_metadata_tree(const char *path)
{
	char *directory;
	char *name;
	ssize_t marker;

	sp_path_split(sp_rstrip_chars(path, "/"), &directory, &name);
	marker = sp_find(name, ".attach.");

	while (marker > 0) {
		const char *tree = sp_strndup(name, (size_t)marker);

		if (sp_fs_is_dir(sp_path_join(*directory ? directory : ".", tree, NULL)))
			return sp_path_join(directory, tree, NULL);

		marker = sp_find_from(name, ".attach.", (size_t)marker + 1);
	}

	return "";
}

/**
 * @brief The directory a path is the fingerprint of.
 *
 * `name.sha256` or `name.<tag>.sha256` beside a directory `name`: every
 * dotted prefix of the file name is tried. Any attach metadata of a tree is
 * one too.
 *
 * @param path  Path to judge; trailing slashes are ignored.
 * @return The directory's path, or "" when the path is no fingerprint.
 */

const char *target_policy_fingerprinted_tree(const char *path)
{
	const char *attached;
	struct sp_strv *parts;
	char *directory;
	char *name;
	bool suffixed = false;
	size_t end;
	size_t i;

	path = sp_rstrip_chars(path, "/");
	attached = target_policy_attach_metadata_tree(path);

	if (*attached)
		return attached;

	sp_path_split(path, &directory, &name);
	parts = sp_split(name, ".");

	for (i = 0; i < SP_ARRAY_LEN(fingerprint_suffixes); i++) {
		if (sp_streq(parts->items[parts->len - 1], fingerprint_suffixes[i]))
			suffixed = true;
	}

	if (parts->len < 2 || !suffixed)
		return "";

	for (end = 1; end < parts->len; end++) {
		const char *tree = sp_join(".", sp_strv_slice(parts, 0, (int64_t)end));

		if (*tree && sp_fs_is_dir(sp_path_join(*directory ? directory : ".", tree, NULL)))
			return sp_path_join(directory, tree, NULL);
	}

	return "";
}

/**
 * @brief The directory a `.git` file names: a worktree's or a submodule's.
 *
 * @param dotgit  Path of the `.git` file.
 * @return The named directory, resolved; "" when the file cannot be read or
 *         does not start with "gitdir:". NULL with a pending error on failure.
 * @exception OSError when the named directory cannot be resolved.
 */

const char *target_policy_gitdir_named_by(const char *dotgit)
{
	char *line = sp_fs_read_text_limit(dotgit, 4096, SP_DECODE_REPLACE);
	ssize_t newline;

	if (!line) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return "";
	}

	newline = sp_find(line, "\n");

	if (newline >= 0)
		line[newline] = '\0';

	if (!sp_startswith(line, "gitdir:"))
		return "";

	return sp_path_realpath(sp_path_join(sp_path_dirname(dotgit), sp_strip(line + 7), NULL));
}

/**
 * @brief Whether a directory is a git directory, whatever its name.
 *
 * @param directory  Directory to look at.
 * @return true when it holds a HEAD beside its objects or its commondir.
 */

static bool is_gitdir(const char *directory)
{
	return sp_fs_is_file(sp_path_join(directory, "HEAD", NULL)) &&
	       (sp_fs_is_dir(sp_path_join(directory, "objects", NULL)) ||
		sp_fs_is_file(sp_path_join(directory, "commondir", NULL)));
}

/**
 * @brief Whether a path is part of a repository's own state.
 *
 * A `.git` component is, file or directory. So is anything inside a git
 * directory with another name, recognised by its HEAD beside its objects or
 * its commondir.
 *
 * @param path  Path to judge; made absolute against the working directory.
 * @return true when the path is git metadata; false with a pending error on
 *         failure (test sp_err()).
 * @exception FileNotFoundError when the path is relative and the working
 *            directory no longer exists.
 */

bool target_policy_is_git_metadata(const char *path)
{
	const char *directory;

	path = normal(path);

	if (!path)
		return false;

	if (sp_strv_contains(sp_split(path, "/"), ".git"))
		return true;

	directory = path;

	for (;;) {
		const char *parent;

		if (is_gitdir(directory))
			return true;

		parent = sp_path_dirname(directory);

		if (sp_streq(parent, directory))
			return false;

		directory = parent;
	}
}

/**
 * @brief A path made absolute and lexically normal, with one leading slash.
 *
 * Two leading slashes may be a root of their own, whose parent is itself: a
 * walk up to "/" would never end. Here "//x" is "/x".
 *
 * @param path  Path as written.
 * @return The normal path; NULL with a pending error on failure.
 * @exception FileNotFoundError when the path is relative and the working
 *            directory no longer exists.
 */

static char *normal(const char *path)
{
	char *absolute = sp_path_abspath(path);

	if (!absolute)
		return NULL;

	if (sp_startswith(absolute, "//"))
		return sp_cat("/", sp_lstrip_chars(absolute, "/"), NULL);

	return absolute;
}

/**
 * @brief The opening of a file, for its generator's marker.
 *
 * @param path  File to read.
 * @return Its first 600 characters; "" when it cannot be read.
 */

static const char *head_of(const char *path)
{
	const char *text = sp_fs_read_text_limit(path, 600, SP_DECODE_REPLACE);

	if (!text) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return "";
	}

	return text;
}

/**
 * @brief Why a path may not be mutated.
 *
 * A refusal of a followed path is remembered for the session, see
 * target_policy_refused_paths().
 *
 * @param path      Target of the mutation; NULL or "" is never refused.
 * @param label     Name of the target in the answer; NULL uses the path.
 * @param follow    false judges a symbolic link as itself, for deleting it.
 *                  Callers with no reason to do so pass true.
 * @param deleting  true when the mutation removes the target: generated
 *                  output the session created itself may then go, while git
 *                  state, snapshot copies and control-plane metadata may not.
 *                  Callers that write pass false.
 * @return The refusal, or "" when the mutation may proceed; NULL with a
 *         pending error when the target could not be judged, which is never
 *         a permission.
 * @exception OSError when the path cannot be resolved.
 */

const char *target_policy_refusal(const char *path, const char *label, bool follow,
				  bool deleting)
{
	const char *answer;

	if (sp_empty(path))
		return "";

	label = sp_empty(label) ? path : label;
	answer = judge(path, label, follow);

	if (!answer)
		return NULL;

	/*
	 * Refused, the deletion names what decided it: a snapshot copy deep in a
	 * build's work directory, not "a generated file".
	 */

	if (deleting && sp_endswith(answer, GENERATED)) {
		const char *reason = provenance_removal_refusal(path, label);

		if (!reason)
			return NULL;

		if (!*reason)
			return "";

		answer = target_policy_deletion_set_refusal(reason);
	}

	if (*answer && follow) {
		const char *real = sp_path_realpath(path);

		if (!real)
			return NULL;

		pthread_mutex_lock(&refused_lock);

		if (!refused)
			refused = sp_set_new();

		sp_set_add(refused, real);
		pthread_mutex_unlock(&refused_lock);
	}

	return answer;
}

/**
 * @brief A deletion refused for one object of what it would remove.
 *
 * @param reason  Why that object may not be removed.
 * @return The refusal naming the deletion set.
 */

char *target_policy_deletion_set_refusal(const char *reason)
{
	return sp_fmt("the deletion set holds protected or pre-existing content: %s",
		      sp_or(reason, ""));
}

/**
 * @brief The files a refusal named in this session, as they resolve.
 *
 * @return A copy of the record; changing it changes nothing here.
 */

struct sp_set *target_policy_refused_paths(void)
{
	struct sp_set *copy;

	pthread_mutex_lock(&refused_lock);
	copy = refused ? sp_set_copy(refused) : sp_set_new();
	pthread_mutex_unlock(&refused_lock);

	return copy;
}

/**
 * @brief Starts a new session's record of refused files.
 */

void target_policy_forget_refused(void)
{
	pthread_mutex_lock(&refused_lock);

	refused = NULL;
	pthread_mutex_unlock(&refused_lock);
}

/**
 * @brief Judges one target: the path as written, the file it reaches, and
 *        either of them as the tree it is when it is a directory.
 *
 * @param path    Target of the mutation.
 * @param label   Name of the target in the answer.
 * @param follow  false judges a symbolic link as itself.
 * @return The refusal, or "" when nothing protects the target; NULL with a
 *         pending error on failure.
 * @exception OSError when the path cannot be resolved.
 */

static const char *judge(const char *path, const char *label, bool follow)
{
	struct sp_strv *candidates = sp_strv_of(path, NULL);
	const char *real;
	size_t count;
	size_t i;

	if (follow) {
		real = sp_path_realpath(path);
	} else {
		char *absolute = sp_path_abspath(path);
		char *parent;

		if (!absolute)
			return NULL;

		parent = sp_path_realpath(sp_path_dirname(absolute));

		if (!parent)
			return NULL;

		real = sp_path_join(parent, sp_path_basename(path), NULL);
	}

	if (!real)
		return NULL;

	if (!sp_streq(real, path))
		sp_strv_push(candidates, real);

	/*
	 * A directory is judged as the tree it is: `mkdir generated` or a write
	 * aimed at `.../generated` itself is a change inside it.
	 */

	count = candidates->len;

	for (i = 0; i < count; i++) {
		const char *item = candidates->items[i];

		if (sp_fs_is_dir(item))
			sp_strv_push(candidates, sp_cat(sp_rstrip_chars(item, "/"), "/", NULL));
	}

	for (i = 0; i < candidates->len; i++) {
		if (target_policy_is_git_metadata(candidates->items[i]))
			return sp_fmt("%s is git metadata — change it through git, "
				      "not by editing it",
				      label);

		SP_PROPAGATE(NULL);
	}

	for (i = 0; i < candidates->len; i++) {
		const char *tree = target_policy_fingerprinted_tree(candidates->items[i]);

		if (*tree)
			return sp_fmt("%s is control-plane metadata: the guard of "
				      "%s/ reads it, and only the build that owns it "
				      "may change it",
				      label, sp_path_basename(tree));
	}

	for (i = 0; i < candidates->len; i++) {
		const char *candidate = candidates->items[i];

		if (sp_re_search_p(GENERATED_PATH, 0, candidate))
			return sp_cat(label, GENERATED, NULL);

		if (target_policy_is_snapshot(candidate))
			return sp_fmt("%s is a snapshot copy", label);
	}

	if (follow && sp_fs_is_file(real) &&
	    !sp_re_search_p(SAVED_CONFIG, 0, sp_path_basename(real))) {
		const char *head = head_of(real);

		if (!head)
			return NULL;

		if (target_policy_says_generated(head))
			return sp_cat(label, GENERATED, NULL);
	}

	return "";
}
