/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Whether a patch series reproduces an attached tree.
 *
 * The recipe's pristine copy and its series are applied in a disposable
 * directory, with the patch tool as do_patch drives it, and the result is
 * compared against the attached tree. The base is pinned by digest, the
 * build-output rules come from the project and the pristine copy, and every
 * failure to establish the result is a failure of the check.
 */

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include <client/harness/safeguards/persistence_check.h>
#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

/*
 * What the attach leaves at the top of a tree and no series describes: the
 * quilt staging do_patch made, and a fetched repository's own metadata.
 */

static const char *const staging[] = { ".git", ".pc", "patches" };

/* A failure of the check whose reason is the message itself. */

static SP_EXC_DEFINE(Failed, Exception);

static pthread_once_t patch_once = PTHREAD_ONCE_INIT;
static Strv *patch_argv;

/**
 * @brief Builds the patch tool's command line.
 */

static void patch_init(void)
{
	patch_argv = Strv::of("patch", "-p1", "--forward", "--batch", "--quiet",
				"--no-backup-if-mismatch", NULL);
}

/**
 * @brief The patch tool's command line, as do_patch drives it.
 *
 * @return A shared list, without the `-d <directory>` it is completed with;
 *         not to be modified.
 */

const Strv *persistence_check_patch(void)
{
	pthread_once(&patch_once, patch_init);

	return patch_argv;
}

/**
 * @brief Builds a result with every other field at its default.
 *
 * @param verified  Whether the series reproduces the tree.
 * @param reason    Why it does not; NULL reads as "".
 * @return The result: no differences, no patches, empty digests, 0 seconds.
 */

PersistenceCheckVerification *PersistenceCheckVerification::create(bool verified,
									    const char *reason)
{
	PersistenceCheckVerification *self =
		SP_NEW(PersistenceCheckVerification);

	self->verified = verified;
	self->reason = reason ? reason : "";
	self->differences = Strv::create();
	self->patches = 0;
	self->base = "";
	self->series = "";
	self->reconstructed = "";
	self->attached = "";
	self->seconds = 0.0;

	return self;
}

/**
 * @brief The result on one line, for the audit and the model.
 *
 * `PERSISTENCE_VERIFIED=true patches=3 differences=0 seconds=1.2 base=...`,
 * each digest cut to 16 characters, with ` reason=...` when there is one.
 *
 * @return The line.
 */

char *PersistenceCheckVerification::summary() const
{
	char *line = sp_fmt("PERSISTENCE_VERIFIED=%s patches=%lld differences=%zu seconds=%.1f "
			    "base=%s series=%s reconstructed=%s attached=%s",
			    this->verified ? "true" : "false", (long long)this->patches,
			    this->differences ? this->differences->len : 0, this->seconds,
			    sp_cpslice(this->base, 0, 16), sp_cpslice(this->series, 0, 16),
			    sp_cpslice(this->reconstructed, 0, 16),
			    sp_cpslice(this->attached, 0, 16));

	if (!sp_empty(this->reason))
		line = sp_cat(line, " reason=", this->reason, NULL);

	return line;
}

/**
 * @brief The hexadecimal SHA-256 of a file's content, read in blocks.
 *
 * @param path  File to hash.
 * @return The digest; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

static char *file_digest(const char *path)
{
	Hash *digest = Hash::create(SP_HASH_SHA256);
	size_t size = 1 << 20;
	char *block = static_cast<char*>(sp_alloc(size));
	int fd = sp_fd_open(path, O_RDONLY, 0);

	if (fd < 0)
		return NULL;

	for (;;) {
		ssize_t got = sp_fd_read(fd, block, size);

		if (got < 0) {
			struct sp_err_state *state = sp_err_fetch();

			sp_fd_close(fd);
			sp_err_restore(state);

			return NULL;
		}

		if (got == 0)
			break;

		Hash::update(digest, block, (size_t)got);
	}

	sp_fd_close(fd);

	return digest->hexdigest();
}

/**
 * @brief One object of a tree: what it is, and where to find what it holds.
 */

struct object {
	const char *kind;  /**< "link", "file" or "other" */
	const char *value; /**< the link's target, the file's path, or "" */
};

/**
 * @brief State of one walk over a tree.
 */

struct walk {
	const char *root;   /**< top of the tree */
	Map *found; /**< relative path -> struct object * */
};

/**
 * @brief Records the objects of one directory of a tree.
 *
 * At the top, the staging is pruned first, so that it is neither descended
 * into nor recorded as a link.
 *
 * @param ctx    The walk.
 * @param entry  Directory visited.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a link cannot be read.
 */

static int visit(void *ctx, struct sp_walk_entry *entry)
{
	struct walk *walk = static_cast<struct walk*>(ctx);
	Strv *names;
	size_t i;
	size_t j;

	if (sp_streq(entry->dirpath, walk->root)) {
		Strv *kept = Strv::create();

		for (i = 0; i < entry->dirnames->len; i++) {
			bool staged = false;

			for (j = 0; j < SP_ARRAY_LEN(staging); j++)
				staged |= sp_streq(entry->dirnames->items[i], staging[j]);

			if (!staged)
				kept->push(entry->dirnames->items[i]);
		}

		entry->dirnames->len = 0;

		for (i = 0; i < kept->len; i++)
			entry->dirnames->push(kept->items[i]);
	}

	names = entry->filenames->copy();

	for (i = 0; i < entry->dirnames->len; i++) {
		if (sp_fs_is_link(sp_path_join(entry->dirpath, entry->dirnames->items[i], NULL)))
			names->push(entry->dirnames->items[i]);
	}

	for (i = 0; i < names->len; i++) {
		const char *path = sp_path_join(entry->dirpath, names->items[i], NULL);
		struct object *object = SP_NEW(struct object);

		if (sp_fs_is_link(path)) {
			object->kind = "link";
			object->value = sp_fs_readlink(path);

			if (!object->value)
				return -1;
		} else if (sp_fs_is_file(path)) {
			object->kind = "file";
			object->value = path;
		} else {
			object->kind = "other";
			object->value = "";
		}

		walk->found->set(sp_path_relpath(path, walk->root), object);
	}

	return 0;
}

/**
 * @brief Every object of a tree, the staging left out.
 *
 * @param root  Top of the tree.
 * @return Relative path -> struct object *; NULL with a pending error.
 * @exception OSError when a link cannot be read.
 */

static Map *objects(const char *root)
{
	struct walk walk = { .root = root, .found = Map::create() };

	if (sp_fs_walk_each(root, false, visit, &walk) < 0)
		return NULL;

	return walk.found;
}

/**
 * @brief What tells one object from another: its kind and its content.
 *
 * @param object  Object of a tree.
 * @return "file:<digest>" for a file, "<kind>:<value>" otherwise; NULL with
 *         a pending error.
 * @exception OSError when a file cannot be read.
 */

static char *identity(const struct object *object)
{
	char *digest;

	if (!sp_streq(object->kind, "file"))
		return sp_cat(object->kind, ":", object->value, NULL);

	digest = file_digest(object->value);

	return digest ? sp_cat("file:", digest, NULL) : NULL;
}

/**
 * @brief Orders two paths by their bytes.
 *
 * @param a    First path.
 * @param b    Second path.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int bytes_cmp(const void *a, const void *b, void *ctx)
{
	(void)ctx;

	return strcmp(static_cast<const char*>(a), static_cast<const char*>(b));
}

/**
 * @brief The paths of a map, sorted by their bytes.
 *
 * @param map  Map keyed by path.
 * @return The sorted paths.
 */

static Vec *sorted_keys(const Map *map)
{
	Vec *keys = Vec::create();
	const char *key;
	void *value;

	SP_MAP_FOREACH(map, key, value) {
		(void)value;
		keys->push((void *)key);
	}

	keys->sort(bytes_cmp, NULL);

	return keys;
}

/**
 * @brief Digest of a set of identities, in the order of their paths' bytes.
 *
 * @param identities  Relative path -> identity (`const char *`).
 * @return The hexadecimal SHA-256.
 */

static char *digest_of(const Map *identities)
{
	Hash *digest = Hash::create(SP_HASH_SHA256);
	Vec *keys = sorted_keys(identities);
	size_t i;

	for (i = 0; i < keys->len; i++) {
		const char *relative = static_cast<const char*>(keys->items[i]);
		const char *value = static_cast<const char*>(identities->get(relative));

		Hash::update(digest, relative, strlen(relative));
		Hash::update(digest, "", 1);
		Hash::update(digest, value, strlen(value));
		Hash::update(digest, "\n", 1);
	}

	return digest->hexdigest();
}

/**
 * @brief Digest of a tree: every object's path, kind and content.
 *
 * The staging the attach leaves at the top (`.git`, `.pc`, `patches`) is left
 * out. A link is identified by its target, a file by its content.
 *
 * @param root  Top of the tree.
 * @return The hexadecimal SHA-256; NULL with a pending error on failure.
 * @exception OSError when an object of the tree cannot be read.
 */

char *persistence_check_tree_digest(const char *root)
{
	Map *found = objects(root);
	Map *identities = Map::create();
	const char *relative;
	void *object;

	if (!found)
		return NULL;

	SP_MAP_FOREACH(found, relative, object) {
		char *value = identity(static_cast<const struct object*>(object));

		if (!value)
			return NULL;

		identities->set(relative, value);
	}

	return digest_of(identities);
}

/**
 * @brief Digest of a series: the name and content of every listed patch.
 *
 * @param patch_dir  Directory holding the patches.
 * @param listed     Patch file names, as the series lists them.
 * @return The hexadecimal SHA-256; NULL with a pending error on failure.
 * @exception OSError when a patch cannot be read.
 */

char *persistence_check_series_digest(const char *patch_dir, const Strv *listed)
{
	Map *identities = Map::create();
	size_t i;

	for (i = 0; listed && i < listed->len; i++) {
		char *value = file_digest(sp_path_join(patch_dir, listed->items[i], NULL));

		if (!value)
			return NULL;

		identities->set(listed->items[i], value);
	}

	return digest_of(identities);
}

/**
 * @brief Reads one quoted string literal of a list.
 *
 * Accepts single and double quotes, an r prefix, and the usual backslash
 * escapes; an unknown escape keeps its backslash.
 *
 * @param text  Literal text.
 * @param pos   Offset of the literal; moved past it.
 * @param out   Receives the string.
 * @return true on success; false when no string literal starts there.
 */

static bool read_string(const char *text, size_t *pos, char **out)
{
	Buf *buf = Buf::create();
	size_t i = *pos;
	bool raw = false;
	char quote;

	if (text[i] == 'r' || text[i] == 'R') {
		raw = true;
		i++;
	} else if ((text[i] == 'u' || text[i] == 'U') && (text[i + 1] == '\'' || text[i + 1] == '"')) {
		i++;
	}

	quote = text[i];

	if (quote != '\'' && quote != '"')
		return false;

	for (i++; text[i] && text[i] != quote; i++) {
		char c = text[i];

		if (c == '\n')
			return false;

		if (c != '\\') {
			buf->addc(c);
			continue;
		}

		c = text[++i];

		if (!c)
			return false;

		if (raw) {
			buf->addc('\\');
			buf->addc(c);
			continue;
		}

		switch (c) {
		case '\n':
			break;
		case '\\':
		case '\'':
		case '"':
			buf->addc(c);
			break;
		case 'n':
			buf->addc('\n');
			break;
		case 't':
			buf->addc('\t');
			break;
		case 'r':
			buf->addc('\r');
			break;
		case 'a':
			buf->addc('\a');
			break;
		case 'b':
			buf->addc('\b');
			break;
		case 'f':
			buf->addc('\f');
			break;
		case 'v':
			buf->addc('\v');
			break;
		default:
			buf->addc('\\');
			buf->addc(c);
			break;
		}
	}

	if (text[i] != quote)
		return false;

	*pos = i + 1;
	*out = sp_strdup(buf->str());

	return true;
}

/**
 * @brief Skips white space.
 *
 * @param text  Literal text.
 * @param pos   Offset; moved past the white space.
 */

static void skip_space(const char *text, size_t *pos)
{
	while (text[*pos] == ' ' || text[*pos] == '\t' || text[*pos] == '\n' ||
	       text[*pos] == '\r' || text[*pos] == '\f' || text[*pos] == '\v' ||
	       (text[*pos] == '\\' && text[*pos + 1] == '\n'))
		*pos += text[*pos] == '\\' ? 2 : 1;
}

/**
 * @brief Evaluates a literal list of strings.
 *
 * Adjacent literals are joined, a trailing comma is allowed.
 *
 * @param text  "[ 'a', 'b' ]".
 * @return The strings; NULL with a pending error.
 * @exception ValueError when the text is not a literal list of strings.
 */

static Strv *literal_list(const char *text)
{
	Strv *items = Strv::create();
	size_t pos = 0;

	skip_space(text, &pos);

	if (text[pos++] != '[')
		return static_cast<Strv*>(sp_raise(&ValueError, "malformed node or string: %s", sp_repr(text)));

	for (;;) {
		char *item;
		char *more;

		skip_space(text, &pos);

		if (text[pos] == ']')
			break;

		if (!read_string(text, &pos, &item))
			return static_cast<Strv*>(sp_raise(&ValueError, "malformed node or string: %s", sp_repr(text)));

		skip_space(text, &pos);

		while (read_string(text, &pos, &more)) {
			item = sp_cat(item, more, NULL);
			skip_space(text, &pos);
		}

		items->push(item);

		if (text[pos] == ',') {
			pos++;
			continue;
		}

		if (text[pos] != ']')
			return static_cast<Strv*>(sp_raise(&ValueError, "malformed node or string: %s", sp_repr(text)));

		break;
	}

	pos++;
	skip_space(text, &pos);

	if (text[pos])
		return static_cast<Strv*>(sp_raise(&ValueError, "malformed node or string: %s", sp_repr(text)));

	return items;
}

/**
 * @brief do_diffcompose's exclude list, read from the project's own class.
 *
 * @param project  Top of the project.
 * @return The patterns, in the order the class lists them; NULL with a
 *         pending error on failure.
 * @exception OSError when the class cannot be read.
 * @exception ValueError when the class holds no `exclude_patterns = [...]`
 *            list, or the list is not a literal one.
 */

Strv *persistence_check_exclude_patterns(const char *project)
{
	const char *source = sp_fs_read_text(sp_path_join(project, PERSISTENCE_CHECK_CLASS, NULL));
	const char *block;
	ssize_t at;
	ssize_t open;
	ssize_t close;

	if (!source)
		return NULL;

	at = sp_find(source, "exclude_patterns = [");

	if (at < 0)
		return static_cast<Strv*>(sp_raise(&ValueError, "substring not found"));

	block = source + at;
	open = sp_find(block, "[");
	close = sp_find(block, "]");

	if (close < 0)
		return static_cast<Strv*>(sp_raise(&ValueError, "substring not found"));

	block = close + 1 > open ? sp_strndup(block + open, (size_t)(close + 1 - open)) : "";

	return literal_list(Re::sub_p("#.*", 0, "", block, 0));
}

/**
 * @brief Seconds left before a deadline.
 *
 * @param deadline  Monotonic time the work must end by.
 * @return The seconds left; 0 with Failed pending once it passed.
 */

static double left_until(double deadline)
{
	double left = deadline - sp_time_monotonic();

	if (left <= 0) {
		sp_raise(&Failed, "reconstruction timed out");

		return 0;
	}

	return left;
}

/**
 * @brief The paths the pristine copy's own .gitignore files ignore.
 *
 * Asked of a throwaway repository, so that no project or user rule takes
 * part.
 *
 * @param base      The pristine copy.
 * @param paths     Relative paths to ask about.
 * @param deadline  Monotonic time the work must end by.
 * @return The ignored paths; NULL with a pending error.
 * @exception Failed when the deadline passed or the rules could not be read.
 * @exception CalledProcessError when the repository cannot be made.
 * @exception TimeoutExpired when git runs past the deadline.
 * @exception OSError when git cannot be run.
 */

static Set *ignored_by_base(const char *base, const Strv *paths,
				      double deadline)
{
	Set *ignored = Set::create();
	struct sp_proc_opts opts = { .capture_output = true, .raise_timeout = true };
	struct sp_proc_result *done;
	struct sp_err_state *state;
	Strv *names;
	char *directory;
	size_t i;

	if (!paths->len)
		return ignored;

	directory = sp_fs_mkdtemp("spearka-ignore-", NULL, NULL);

	if (!directory)
		return NULL;

	opts.check = true;
	opts.timeout = left_until(deadline);
	done = sp_err() ? NULL
			: sp_proc_run(Strv::of("git", "init", "-q", directory, NULL), &opts);

	if (done) {
		Buf *joined = Buf::create();

		for (i = 0; i < paths->len; i++) {
			if (i)
				joined->addn("", 1);

			joined->add(paths->items[i]);
		}

		opts.check = false;
		opts.timeout = left_until(deadline);
		opts.input = joined->data;
		opts.input_len = joined->len;

		done = sp_err() ? NULL
				: sp_proc_run(Strv::of("git", "-c", "core.excludesFile=/dev/null",
							 "--git-dir",
							 sp_path_join(directory, ".git", NULL),
							 "--work-tree", base, "check-ignore",
							 "--no-index", "-z", "--stdin", NULL),
					      &opts);
	}

	state = sp_err_fetch();
	sp_fs_rmtree(directory, true);
	sp_err_restore(state);

	if (!done)
		return NULL;

	if (done->returncode != 0 && done->returncode != 1)
		return static_cast<Set*>(sp_raise(&Failed, "the ignore rules could not be read"));

	names = Strv::create();

	for (i = 0; i < done->out_len;) {
		size_t len = strnlen(done->out + i, done->out_len - i);

		names->push(sp_strndup(done->out + i, len));
		i += len + 1;
	}

	for (i = 0; i < names->len; i++) {
		if (*names->items[i])
			Set::add(ignored, names->items[i]);
	}

	return ignored;
}

/**
 * @brief Applies the series to a copy of the base, patch by patch.
 *
 * @param patch_dir  Directory holding the patches.
 * @param listed     Patch file names, in the order they apply.
 * @param top        The copy.
 * @param deadline   Monotonic time the work must end by.
 * @return 0, or -1 with a pending error.
 * @exception Failed when a patch does not apply or the deadline passed.
 * @exception TimeoutExpired when the patch tool runs past the deadline.
 * @exception OSError when a patch cannot be opened or the tool run.
 */

static int apply(const char *patch_dir, const Strv *listed, const char *top,
		 double deadline)
{
	size_t i;

	for (i = 0; i < listed->len; i++) {
		struct sp_proc_opts opts = { .capture_output = true, .raise_timeout = true };
		Strv *argv = persistence_check_patch()->copy();
		struct sp_proc_result *done = NULL;
		struct sp_err_state *state;
		int fd;

		fd = sp_fd_open(sp_path_join(patch_dir, listed->items[i], NULL), O_RDONLY, 0);

		if (fd < 0)
			return -1;

		argv->push("-d");
		argv->push(top);
		opts.stdin_mode = SP_PROC_FD;
		opts.stdin_fd = fd;
		opts.timeout = left_until(deadline);

		if (!sp_err())
			done = sp_proc_run(argv, &opts);

		state = sp_err_fetch();
		sp_fd_close(fd);
		sp_err_restore(state);

		if (!done)
			return -1;

		if (done->returncode != 0)
			return SP_RAISE_INT(&Failed, "%s does not apply", listed->items[i]);
	}

	return 0;
}

/**
 * @brief Whether a rebuilt object is a deletion: a file the series emptied.
 *
 * @param object  Object of the rebuilt tree.
 * @return true for an empty file; false with a pending error on failure.
 * @exception OSError when the file cannot be looked at.
 */

static bool deleted(const struct object *object)
{
	return sp_streq(object->kind, "file") && sp_fs_getsize(object->value) == 0;
}

/**
 * @brief Whether a link only the attached tree holds is the recipe's own.
 *
 * @param base    The pristine copy.
 * @param path    Relative path of the link.
 * @param object  The link in the attached tree.
 * @return true when the patched source beside the pristine copy holds the
 *         same link.
 */

static bool recipe_link(const char *base, const char *path, const struct object *object)
{
	const char *source = sp_path_join(sp_removesuffix(base, ".pristine"), path, NULL);
	const char *target;

	if (!sp_streq(object->kind, "link") || !sp_fs_is_link(source))
		return false;

	target = sp_fs_readlink(source);

	return target && sp_streq(target, object->value);
}

/**
 * @brief Whether a component of a path matches one of the exclude patterns.
 *
 * @param path      Relative path.
 * @param patterns  Shell patterns.
 * @return true on a match.
 */

static bool named_as_output(const char *path, const Strv *patterns)
{
	Strv *parts = sp_split(path, "/");
	size_t i;
	size_t j;

	for (i = 0; i < parts->len; i++) {
		for (j = 0; patterns && j < patterns->len; j++) {
			if (sp_fnmatch(parts->items[i], patterns->items[j]))
				return true;
		}
	}

	return false;
}

/**
 * @brief What differs between the attached tree and the rebuilt one.
 *
 * @param attached         The attached tree.
 * @param rebuilt          The tree reconstructed from the base and the series.
 * @param base             The pristine copy, whose ignore rules apply.
 * @param patterns         The build's exclude patterns, matched on each
 *                         component of a path one side alone holds.
 * @param deadline         Monotonic time by which the comparison must end.
 * @param attached_digest  Receives the digest of the attached state compared.
 * @param rebuilt_digest   Receives the digest of the rebuilt state compared.
 * @return One line per difference, empty when the trees agree; NULL with a
 *         pending error on failure, and then the digests are untouched.
 * @exception OSError when an object of either tree cannot be read.
 * @exception Exception when the deadline passed, the ignore rules could not
 *            be read, or git could not be run.
 */

Strv *persistence_check_differences(const char *attached, const char *rebuilt,
					      const char *base, const Strv *patterns,
					      double deadline, char **attached_digest,
					      char **rebuilt_digest)
{
	Map *mine = objects(attached);
	Map *theirs;
	Map *left = Map::create();
	Map *right = Map::create();
	Strv *found = Strv::create();
	Strv *unnamed = Strv::create();
	Set *output = Set::create();
	Set *ignored;
	Vec *alone = Vec::create();
	Vec *both = Vec::create();
	Vec *keys;
	size_t i;

	if (!mine)
		return NULL;

	theirs = objects(rebuilt);

	if (!theirs)
		return NULL;

	keys = sorted_keys(mine);

	for (i = 0; i < keys->len; i++)
		(theirs->has(static_cast<const char*>(keys->items[i])) ? both : alone)->push(keys->items[i]);

	keys = sorted_keys(theirs);

	for (i = 0; i < keys->len; i++) {
		if (!mine->has(static_cast<const char*>(keys->items[i])))
			alone->push(keys->items[i]);
	}

	alone->sort(bytes_cmp, NULL);

	for (i = 0; i < alone->len; i++) {
		if (named_as_output(static_cast<const char*>(alone->items[i]), patterns))
			Set::add(output, static_cast<const char*>(alone->items[i]));
		else
			unnamed->push(static_cast<const char*>(alone->items[i]));
	}

	ignored = ignored_by_base(base, unnamed, deadline);

	if (!ignored)
		return NULL;

	output->update(ignored);

	for (i = 0; i < alone->len; i++) {
		const char *path = static_cast<const char*>(alone->items[i]);
		struct object *object;
		char *value;

		if (Set::has(output, path))
			continue;

		object = static_cast<struct object*>(theirs->get(path));

		if (object) {
			bool empty = deleted(object);

			if (sp_err())
				return NULL;

			if (empty)
				continue;
		}

		object = static_cast<struct object*>(mine->get(path));

		if (object && recipe_link(base, path, object))
			continue;

		SP_PROPAGATE(NULL);

		if (object) {
			found->push(sp_cat(path, ": not reproduced by the series", NULL));
			value = identity(object);

			if (!value)
				return NULL;

			left->set(path, value);
		} else {
			found->push(
				     sp_cat(path, ": in the series, not in the attached tree", NULL));
			value = identity(static_cast<const struct object*>(theirs->get(path)));

			if (!value)
				return NULL;

			right->set(path, value);
		}
	}

	for (i = 0; i < both->len; i++) {
		const char *path = static_cast<const char*>(both->items[i]);
		char *mine_value;
		char *their_value;

		left_until(deadline);
		SP_PROPAGATE(NULL);
		mine_value = identity(static_cast<const struct object*>(mine->get(path)));

		if (!mine_value)
			return NULL;

		their_value = identity(static_cast<const struct object*>(theirs->get(path)));

		if (!their_value)
			return NULL;

		left->set(path, mine_value);
		right->set(path, their_value);

		if (!sp_streq(mine_value, their_value))
			found->push(sp_cat(path, ": differs from the series", NULL));
	}

	*attached_digest = digest_of(left);
	*rebuilt_digest = digest_of(right);

	return found;
}

/**
 * @brief The steps of one check, any of which may fail.
 *
 * @param tree       The attached tree.
 * @param base       The pristine copy.
 * @param pinned     Digest the session pinned for the pristine copy.
 * @param patterns   The build's exclude patterns.
 * @param patch_dir  Directory holding the patches.
 * @param listed     Patch file names.
 * @param deadline   Monotonic time the check must end by.
 * @param scratch    Receives the disposable directory once it exists.
 * @param facts      The result, filled in as facts are established.
 * @return 0 when the series reproduces the tree; -1 with a pending error.
 */

static int check(const char *tree, const char *base, const char *pinned,
		 const Strv *patterns, const char *patch_dir,
		 const Strv *listed, double deadline, char **scratch,
		 PersistenceCheckVerification *facts)
{
	struct sp_proc_opts opts = { .capture_output = true, .check = true, .raise_timeout = true };
	Strv *found;
	char *attached = NULL;
	char *reconstructed = NULL;
	const char *top;
	const char *digest;

	*scratch = sp_fs_mkdtemp("spearka-persistence-", NULL, NULL);

	if (!*scratch)
		return -1;

	top = sp_path_join(*scratch, "tree", NULL);
	digest = persistence_check_series_digest(patch_dir, listed);

	if (!digest)
		return -1;

	facts->series = digest;
	opts.timeout = left_until(deadline);
	SP_PROPAGATE(-1);

	if (!sp_proc_run(Strv::of("cp", "-a", "--reflink=auto", base, top, NULL), &opts))
		return -1;

	digest = persistence_check_tree_digest(top);

	if (!digest)
		return -1;

	facts->base = digest;

	if (!sp_streq(facts->base, sp_or(pinned, "")))
		return SP_RAISE_INT(&Failed, "the pristine copy is not the one this session pinned");

	if (apply(patch_dir, listed, top, deadline) < 0)
		return -1;

	found = persistence_check_differences(tree, top, base, patterns, deadline, &attached,
					      &reconstructed);

	if (!found)
		return -1;

	facts->attached = attached;
	facts->reconstructed = reconstructed;
	facts->differences = found;

	if (found->len)
		return SP_RAISE_INT(&Failed, "the series does not reproduce the attached tree");

	return 0;
}

/**
 * @brief Reconstructs a tree from its base and its series, and compares.
 *
 * Works on a copy of the base in a disposable directory, removed before
 * returning. Every failure, of any kind, is reported in the result's reason.
 *
 * @param tree       The attached tree.
 * @param base       The pristine copy.
 * @param pinned     Digest the session pinned for the pristine copy.
 * @param patterns   The build's exclude patterns.
 * @param patch_dir  Directory holding the patches.
 * @param listed     Patch file names, in the order they apply.
 * @param timeout    Seconds the whole check may take;
 *                   PERSISTENCE_CHECK_TIMEOUT_SECONDS by default.
 * @return The result. NULL only with a pending KeyboardInterrupt.
 */

PersistenceCheckVerification *
persistence_check_verify(const char *tree, const char *base, const char *pinned,
			 const Strv *patterns, const char *patch_dir,
			 const Strv *listed, double timeout)
{
	PersistenceCheckVerification *facts = PersistenceCheckVerification::create(false, "");
	double started = sp_time_monotonic();
	struct sp_err_state *state;
	const char *reason = "";
	char *scratch = NULL;
	int rc;

	listed = listed ? listed : Strv::create();
	facts->patches = (int64_t)listed->len;
	rc = check(tree, base, pinned, patterns, patch_dir, listed, started + timeout, &scratch,
		   facts);

	if (rc < 0) {
		if (sp_err_is(&Failed)) {
			reason = sp_strdup(sp_err_msg());
		} else if (sp_err_is(&TimeoutExpired)) {
			reason = "reconstruction timed out";
		} else if (sp_err_is(&Exception)) {
			reason = sp_fmt("reconstruction failed: %s: %s", sp_err_type()->name,
					sp_err_msg());
		} else {
			state = sp_err_fetch();

			if (scratch)
				sp_fs_rmtree(scratch, true);

			sp_err_restore(state);

			return NULL;
		}

		sp_err_clear();
	}

	if (scratch)
		sp_fs_rmtree(scratch, true);

	facts->verified = rc == 0;
	facts->reason = reason;
	facts->seconds = sp_time_monotonic() - started;

	return facts;
}
