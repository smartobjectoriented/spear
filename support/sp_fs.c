/* SPDX-License-Identifier: Apache-2.0 */
/* Files, paths and the process environment. */

#include "sp_fs.h"

#include <dirent.h>
#include <gnu/libc-version.h>
#include <errno.h>
#include <pwd.h>
#include <stdlib.h>
#include <sys/random.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/xattr.h>
#include <time.h>

const struct sp_exc_type ShutilError = { "Error", &OSError };

SP_EXC_DEFINE(SameFileError, ShutilError);

extern char **environ;

/**
 * @brief Reads a NULL string as "".
 *
 * @param s  String or NULL.
 * @return s, or "".
 */

static const char *nn(const char *s)
{
	return s ? s : "";
}

/**
 * @brief Raises the OSError of an errno for a call that takes two paths.
 *
 * The message names both, "'src' -> 'dst'", which sp_raise_errno() cannot
 * write; the errno goes to the payload.
 *
 * @param err  errno of the failed call.
 * @param src  First path.
 * @param dst  Second path.
 * @return Always -1.
 */

static int raise_errno2(int err, const char *src, const char *dst)
{
	const struct sp_exc_type *type;

	sp_raise_errno(err, NULL);
	type = sp_err_type();
	sp_raise_with(type,
		      spv_dict_of("errno", spv_int(err), "filename", spv_str(src),
				  "filename2", spv_str(dst), NULL),
		      "[Errno %d] %s: %s -> %s", err, strerror(err), sp_repr(src), sp_repr(dst));

	return -1;
}

/**
 * @brief Raises the OSError of an errno and returns the int sentinel.
 *
 * @param err   errno of the failed call.
 * @param path  Path named in the message, or NULL.
 * @return Always -1.
 */

static int fail(int err, const char *path)
{
	sp_raise_errno(err, path);

	return -1;
}

/**
 * @brief Appends one component to a path, an absolute one replacing it.
 *
 * @param path  Path so far.
 * @param part  Component to add.
 * @return The joined path.
 */

static char *join2(const char *path, const char *part)
{
	size_t n = strlen(path);

	if (part[0] == '/')
		return sp_strdup(part);

	if (n == 0 || path[n - 1] == '/')
		return sp_cat(path, part, NULL);

	return sp_cat(path, "/", part, NULL);
}

char *sp_path_join(const char *first, ...)
{
	va_list ap;
	char *path;
	const char *part;

	if (!first)
		return sp_strdup("");

	path = sp_strdup(first);
	va_start(ap, first);

	while ((part = va_arg(ap, const char *)))
		path = join2(path, part);

	va_end(ap);

	return path;
}

char *sp_path_joinv(const struct sp_strv *parts)
{
	char *path = sp_strdup("");
	size_t i;

	for (i = 0; parts && i < parts->len; i++)
		path = i ? join2(path, nn(parts->items[i])) : sp_strdup(nn(parts->items[i]));

	return path;
}

void sp_path_split(const char *path, char **head, char **tail)
{
	const char *slash;
	size_t i, n, k;
	bool only_slashes = true;

	path = nn(path);
	slash = strrchr(path, '/');
	i = slash ? (size_t)(slash - path) + 1 : 0;

	if (tail)
		*tail = sp_strdup(path + i);

	if (!head)
		return;

	for (k = 0; k < i; k++)
		if (path[k] != '/')
			only_slashes = false;

	n = i;

	if (!only_slashes)
		while (n > 0 && path[n - 1] == '/')
			n--;

	*head = sp_strndup(path, n);
}

char *sp_path_dirname(const char *path)
{
	char *head;

	sp_path_split(path, &head, NULL);

	return head;
}

char *sp_path_basename(const char *path)
{
	char *tail;

	sp_path_split(path, NULL, &tail);

	return tail;
}

void sp_path_splitext(const char *path, char **root, char **ext)
{
	const char *slash, *dot, *p;
	size_t cut;

	path = nn(path);
	cut = strlen(path);
	slash = strrchr(path, '/');
	dot = strrchr(path, '.');

	if (dot && (!slash || dot > slash)) {
		for (p = slash ? slash + 1 : path; p < dot; p++) {
			if (*p != '.') {
				cut = (size_t)(dot - path);
				break;
			}
		}
	}

	if (root)
		*root = sp_strndup(path, cut);

	if (ext)
		*ext = sp_strdup(path + cut);
}

char *sp_path_normpath(const char *path)
{
	struct sp_strv *comps, *kept = sp_strv_new();
	size_t slashes = 0, i;
	char *joined;

	path = nn(path);

	if (!*path)
		return sp_strdup(".");

	if (path[0] == '/')
		slashes = (path[1] == '/' && path[2] != '/') ? 2 : 1;

	comps = sp_split(path, "/");

	for (i = 0; i < comps->len; i++) {
		const char *comp = comps->items[i];

		if (!*comp || sp_streq(comp, "."))
			continue;

		if (!sp_streq(comp, "..") || (!slashes && !kept->len) ||
		    (kept->len && sp_streq(kept->items[kept->len - 1], "..")))
			sp_strv_push(kept, comp);
		else if (kept->len)
			kept->len--;
	}

	joined = sp_cat(slashes == 2 ? "//" : slashes == 1 ? "/" : "", sp_join("/", kept), NULL);

	return *joined ? joined : sp_strdup(".");
}

bool sp_path_isabs(const char *path)
{
	return nn(path)[0] == '/';
}

char *sp_fs_getcwd(void)
{
	char *cwd = getcwd(NULL, 0), *copy;

	if (!cwd)
		return sp_raise_errno(errno, NULL);

	copy = sp_strdup(cwd);
	free(cwd);

	return copy;
}

char *sp_path_abspath(const char *path)
{
	char *cwd;

	path = nn(path);

	if (path[0] != '/') {
		cwd = sp_fs_getcwd();

		if (!cwd)
			return NULL;

		path = join2(cwd, path);
	}

	return sp_path_normpath(path);
}

/**
 * @brief Reads the target of a symbolic link without raising.
 *
 * @param path  Link to read.
 * @return The target, or NULL with errno set.
 */

static char *read_link(const char *path)
{
	size_t cap = 256;

	for (;;) {
		char *buf = sp_alloc_atomic(cap + 1);
		ssize_t n = readlink(path, buf, cap);

		if (n < 0)
			return NULL;

		if ((size_t)n < cap) {
			buf[n] = '\0';

			return buf;
		}

		cap *= 2;
	}
}

/**
 * @brief Resolves the components of rest one by one on top of path.
 *
 * A link is replaced by its resolved target; the links being resolved are
 * tracked in seen so that a loop is detected instead of followed for ever.
 *
 * @param path     Part already resolved; "" for a relative start.
 * @param rest     Components still to resolve.
 * @param strict   Fail on a missing component or on a loop.
 * @param seen     Link path to its resolution, NULL while being resolved.
 * @param ok       Set to false when a loop cut the resolution short.
 * @param loop_at  Receives the link where a loop was found in strict mode.
 * @return The resolved path; NULL with a pending error.
 */

static char *join_realpath(const char *path, const char *rest, bool strict, struct sp_map *seen,
			   bool *ok, const char **loop_at)
{
	char *name, *tail, *head, *last, *newpath, *target;
	struct stat st;
	bool is_link, sub_ok;

	*ok = true;

	if (rest[0] == '/') {
		rest++;
		path = "/";
	}

	while (*rest) {
		sp_partition(rest, "/", &name, &tail);
		rest = tail;

		if (!*name || sp_streq(name, "."))
			continue;

		if (sp_streq(name, "..")) {
			if (*path) {
				sp_path_split(path, &head, &last);
				path = head;

				if (sp_streq(last, ".."))
					path = sp_path_join(path, "..", "..", NULL);
			} else {
				path = "..";
			}

			continue;
		}

		newpath = join2(path, name);

		if (lstat(newpath, &st) < 0) {
			if (strict)
				return sp_raise_errno(errno, newpath);

			is_link = false;
		} else {
			is_link = S_ISLNK(st.st_mode);
		}

		if (!is_link) {
			path = newpath;
			continue;
		}

		if (sp_map_has(seen, newpath)) {
			const char *known = sp_map_get(seen, newpath);

			if (known) {
				path = known;
				continue;
			}

			if (strict) {
				*loop_at = newpath;

				return sp_raise_errno(ELOOP, newpath);
			}

			*ok = false;

			return join2(newpath, rest);
		}

		sp_map_set(seen, newpath, NULL);
		target = read_link(newpath);

		if (!target)
			return sp_raise_errno(errno, newpath);

		path = join_realpath(path, target, strict, seen, &sub_ok, loop_at);

		if (!path)
			return NULL;

		if (!sub_ok) {
			*ok = false;

			return join2(path, rest);
		}

		sp_map_set(seen, newpath, (void *)path);
	}

	return (char *)path;
}

/**
 * @brief Canonical absolute form of a path.
 *
 * @param path     Path to resolve.
 * @param strict   Fail on a missing component or on a loop.
 * @param loop_at  Receives the link where a loop was found in strict mode.
 * @return The canonical path; NULL with a pending error.
 */

static char *real_path(const char *path, bool strict, const char **loop_at)
{
	bool ok;
	char *resolved = join_realpath("", nn(path), strict, sp_map_new(), &ok, loop_at);

	if (!resolved)
		return NULL;

	return sp_path_abspath(resolved);
}

char *sp_path_realpath(const char *path)
{
	const char *loop_at = NULL;

	return real_path(path, false, &loop_at);
}

char *sp_path_resolve(const char *path, bool strict)
{
	const char *loop_at = NULL;
	char *resolved = real_path(path, strict, &loop_at);
	struct stat st;

	if (!resolved) {
		if (loop_at)
			sp_raise(&RuntimeError, "Symlink loop from %s", sp_repr(loop_at));

		return NULL;
	}

	if (!strict && stat(resolved, &st) < 0 && errno == ELOOP)
		return sp_raise(&RuntimeError, "Symlink loop from %s", sp_repr(resolved));

	return resolved;
}

/**
 * @brief Splits a path on "/" and drops the empty components.
 *
 * @param path  Path to split.
 * @return Its non-empty components.
 */

static struct sp_strv *components(const char *path)
{
	struct sp_strv *pieces = sp_split(path, "/"), *out = sp_strv_new();
	size_t i;

	for (i = 0; i < pieces->len; i++)
		if (*pieces->items[i])
			sp_strv_push(out, pieces->items[i]);

	return out;
}

char *sp_path_relpath(const char *path, const char *start)
{
	struct sp_strv *start_list, *path_list, *rel = sp_strv_new();
	char *start_abs, *path_abs;
	size_t i = 0, k;

	path = nn(path);

	if (!*path)
		return sp_raise(&ValueError, "no path specified");

	start_abs = sp_path_abspath(start ? start : ".");

	if (!start_abs)
		return NULL;

	path_abs = sp_path_abspath(path);

	if (!path_abs)
		return NULL;

	start_list = components(start_abs);
	path_list = components(path_abs);

	while (i < start_list->len && i < path_list->len &&
	       sp_streq(start_list->items[i], path_list->items[i]))
		i++;

	for (k = i; k < start_list->len; k++)
		sp_strv_push(rel, "..");

	for (k = i; k < path_list->len; k++)
		sp_strv_push(rel, path_list->items[k]);

	if (!rel->len)
		return sp_strdup(".");

	return sp_join("/", rel);
}

char *sp_path_commonpath(const struct sp_strv *paths)
{
	struct sp_strv *common = NULL;
	bool absolute = false;
	size_t i, k;

	if (!paths || !paths->len)
		return sp_raise(&ValueError, "commonpath() arg is an empty sequence");

	for (i = 0; i < paths->len; i++) {
		const char *path = nn(paths->items[i]);
		struct sp_strv *pieces = sp_split(path, "/"), *parts = sp_strv_new();

		if (i == 0)
			absolute = path[0] == '/';
		else if (absolute != (path[0] == '/'))
			return sp_raise(&ValueError, "Can't mix absolute and relative paths");

		for (k = 0; k < pieces->len; k++)
			if (*pieces->items[k] && !sp_streq(pieces->items[k], "."))
				sp_strv_push(parts, pieces->items[k]);

		if (!common) {
			common = parts;
			continue;
		}

		for (k = 0; k < common->len && k < parts->len; k++)
			if (!sp_streq(common->items[k], parts->items[k]))
				break;

		common->len = k;
	}

	return sp_cat(absolute ? "/" : "", sp_join("/", common), NULL);
}

char *sp_path_commonprefix(const struct sp_strv *items)
{
	const char *first;
	size_t n, i, k;

	if (!items || !items->len)
		return sp_strdup("");

	first = nn(items->items[0]);
	n = strlen(first);

	for (i = 1; i < items->len; i++) {
		const char *other = nn(items->items[i]);

		for (k = 0; k < n && other[k] == first[k]; k++)
			;

		n = k;
	}

	/* Not in the middle of a character: the comparison is by code point. */

	while (n > 0 && ((unsigned char)first[n] & 0xC0) == 0x80)
		n--;

	return sp_strndup(first, n);
}

char *sp_path_expanduser(const char *path)
{
	const char *slash, *home = NULL;
	struct passwd pw, *found = NULL;
	char buf[16384];
	size_t i, n;

	path = nn(path);

	if (path[0] != '~')
		return sp_strdup(path);

	slash = strchr(path + 1, '/');
	i = slash ? (size_t)(slash - path) : strlen(path);

	if (i == 1) {
		home = getenv("HOME");

		if (!home) {
			if (getpwuid_r(getuid(), &pw, buf, sizeof(buf), &found) != 0 || !found)
				return sp_strdup(path);

			home = found->pw_dir;
		}
	} else {
		if (getpwnam_r(sp_strndup(path + 1, i - 1), &pw, buf, sizeof(buf), &found) != 0 ||
		    !found)
			return sp_strdup(path);

		home = found->pw_dir;
	}

	n = strlen(home);

	while (n > 0 && home[n - 1] == '/')
		n--;

	home = sp_cat(sp_strndup(home, n), path + i, NULL);

	return *home ? (char *)home : sp_strdup("/");
}

char *sp_path_home(void)
{
	return sp_path_expanduser("~");
}

/**
 * @brief Whether a byte may be part of a variable name: ASCII letter, digit, "_".
 *
 * @param c  Byte to test.
 * @return true for a name character.
 */

static bool is_word(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

char *sp_path_expandvars(const char *path)
{
	struct sp_buf *buf = sp_buf_new();
	const char *p = nn(path), *end, *value;
	char *name;

	while (*p) {
		if (*p != '$') {
			sp_buf_addc(buf, *p++);
			continue;
		}

		if (p[1] == '{' && (end = strchr(p + 2, '}'))) {
			name = sp_strndup(p + 2, (size_t)(end - p - 2));
			end++;
		} else if (is_word(p[1])) {
			for (end = p + 1; is_word(*end); end++)
				;

			name = sp_strndup(p + 1, (size_t)(end - p - 1));
		} else {
			sp_buf_addc(buf, *p++);
			continue;
		}

		value = getenv(name);

		if (value)
			sp_buf_add(buf, value);
		else
			sp_buf_addn(buf, p, (size_t)(end - p));

		p = end;
	}

	return sp_buf_str(buf);
}

/** A path as a path object holds it: its root and its components. */

struct pure {
	const char *root;	/**< "", "/" or "//". */
	struct sp_strv *tail;	/**< Components, without "" and ".". */
};

/**
 * @brief Parses a path the way a path object does.
 *
 * @param path  Path as written.
 * @return Its root and components.
 */

static struct pure pure_parse(const char *path)
{
	struct pure p;
	const char *rel = nn(path);
	struct sp_strv *pieces;
	size_t i;

	if (rel[0] != '/') {
		p.root = "";
	} else if (rel[1] != '/' || rel[2] == '/') {
		p.root = "/";
		rel += 1;
	} else {
		p.root = "//";
		rel += 2;
	}

	p.tail = sp_strv_new();
	pieces = sp_split(rel, "/");

	for (i = 0; i < pieces->len; i++)
		if (*pieces->items[i] && !sp_streq(pieces->items[i], "."))
			sp_strv_push(p.tail, pieces->items[i]);

	return p;
}

/**
 * @brief Writes a root and the first n components back as a path.
 *
 * @param root  Root of the path.
 * @param tail  Components.
 * @param n     Number of components to keep.
 * @return The text, "." when it would be empty.
 */

static char *pure_format(const char *root, const struct sp_strv *tail, size_t n)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	sp_buf_add(buf, root);

	for (i = 0; i < n; i++) {
		if (i)
			sp_buf_addc(buf, '/');

		sp_buf_add(buf, tail->items[i]);
	}

	if (!buf->len)
		return sp_strdup(".");

	return sp_buf_str(buf);
}

char *sp_path_pure(const char *path)
{
	struct pure p = pure_parse(path);

	return pure_format(p.root, p.tail, p.tail->len);
}

char *sp_path_div(const char *base, ...)
{
	va_list ap;
	char *path;
	const char *part;

	if (!base)
		return sp_strdup(".");

	path = sp_strdup(base);
	va_start(ap, base);

	while ((part = va_arg(ap, const char *)))
		path = join2(path, part);

	va_end(ap);

	return sp_path_pure(path);
}

char *sp_path_parent(const char *path)
{
	struct pure p = pure_parse(path);

	return pure_format(p.root, p.tail, p.tail->len ? p.tail->len - 1 : 0);
}

struct sp_strv *sp_path_parents(const char *path)
{
	struct pure p = pure_parse(path);
	struct sp_strv *out = sp_strv_new();
	size_t n;

	for (n = p.tail->len; n > 0; n--)
		sp_strv_push(out, pure_format(p.root, p.tail, n - 1));

	return out;
}

char *sp_path_name(const char *path)
{
	struct pure p = pure_parse(path);

	return sp_strdup(p.tail->len ? p.tail->items[p.tail->len - 1] : "");
}

/**
 * @brief Offset of the dot that starts the suffix of a name.
 *
 * @param name  Last component of a path.
 * @return The offset, or the length of the name when it has no suffix.
 */

static size_t suffix_at(const char *name)
{
	const char *dot = strrchr(name, '.');
	size_t n = strlen(name);

	if (dot && dot > name && (size_t)(dot - name) < n - 1)
		return (size_t)(dot - name);

	return n;
}

char *sp_path_suffix(const char *path)
{
	char *name = sp_path_name(path);

	return sp_strdup(name + suffix_at(name));
}

char *sp_path_stem(const char *path)
{
	char *name = sp_path_name(path);

	return sp_strndup(name, suffix_at(name));
}

struct sp_strv *sp_path_suffixes(const char *path)
{
	const char *name = sp_path_name(path);
	struct sp_strv *out = sp_strv_new(), *pieces;
	size_t i;

	if (sp_endswith(name, "."))
		return out;

	while (*name == '.')
		name++;

	pieces = sp_split(name, ".");

	for (i = 1; i < pieces->len; i++)
		sp_strv_push(out, sp_cat(".", pieces->items[i], NULL));

	return out;
}

struct sp_strv *sp_path_parts(const char *path)
{
	struct pure p = pure_parse(path);
	struct sp_strv *out = sp_strv_new();

	if (*p.root)
		sp_strv_push(out, p.root);

	sp_strv_extend(out, p.tail);

	return out;
}

/**
 * @brief Raises the error of a path that has no last component to replace.
 *
 * @param p  Parsed path.
 * @return Always NULL.
 */

static char *empty_name(const struct pure *p)
{
	return sp_raise(&ValueError, "PosixPath(%s) has an empty name",
			sp_repr(pure_format(p->root, p->tail, p->tail->len)));
}

char *sp_path_with_name(const char *path, const char *name)
{
	struct pure p = pure_parse(path);

	name = nn(name);

	if (!p.tail->len)
		return empty_name(&p);

	if (!*name || strchr(name, '/') || sp_streq(name, "."))
		return sp_raise(&ValueError, "Invalid name %s", sp_repr(name));

	p.tail->items[p.tail->len - 1] = name;

	return pure_format(p.root, p.tail, p.tail->len);
}

char *sp_path_with_stem(const char *path, const char *stem)
{
	return sp_path_with_name(path, sp_cat(nn(stem), sp_path_suffix(path), NULL));
}

char *sp_path_with_suffix(const char *path, const char *suffix)
{
	struct pure p = pure_parse(path);
	const char *name;

	suffix = nn(suffix);

	if (strchr(suffix, '/') || (*suffix && suffix[0] != '.') || sp_streq(suffix, "."))
		return sp_raise(&ValueError, "Invalid suffix %s", sp_repr(suffix));

	if (!p.tail->len)
		return empty_name(&p);

	name = p.tail->items[p.tail->len - 1];
	p.tail->items[p.tail->len - 1] = sp_cat(sp_strndup(name, suffix_at(name)), suffix, NULL);

	return pure_format(p.root, p.tail, p.tail->len);
}

/**
 * @brief Whether b's components start a's, under the same root.
 *
 * @param a  Parsed path.
 * @param b  Parsed candidate ancestor.
 * @return true when b is a or one of its logical ancestors.
 */

static bool pure_under(const struct pure *a, const struct pure *b)
{
	size_t i;

	if (!sp_streq(a->root, b->root) || b->tail->len > a->tail->len)
		return false;

	for (i = 0; i < b->tail->len; i++)
		if (!sp_streq(a->tail->items[i], b->tail->items[i]))
			return false;

	return true;
}

bool sp_path_is_relative_to(const char *path, const char *other)
{
	struct pure a = pure_parse(path), b = pure_parse(other);

	return pure_under(&a, &b);
}

char *sp_path_relative_to(const char *path, const char *other)
{
	struct pure a = pure_parse(path), b = pure_parse(other);
	char *rest;

	if (!pure_under(&a, &b))
		return sp_raise(&ValueError, "%s is not in the subpath of %s",
				sp_repr(pure_format(a.root, a.tail, a.tail->len)),
				sp_repr(pure_format(b.root, b.tail, b.tail->len)));

	rest = sp_join("/", sp_strv_slice(a.tail, (int64_t)b.tail->len, SP_END));

	return *rest ? rest : sp_strdup(".");
}

char *sp_path_as_uri(const char *path)
{
	struct sp_buf *buf = sp_buf_new();
	const unsigned char *p;

	if (!sp_path_isabs(path))
		return sp_raise(&ValueError, "relative path can't be expressed as a file URI");

	sp_buf_add(buf, "file://");

	for (p = (const unsigned char *)sp_path_pure(path); *p; p++) {
		if (is_word((char)*p) || strchr("/.-~", *p))
			sp_buf_addc(buf, (char)*p);
		else
			sp_buf_addf(buf, "%%%02X", *p);
	}

	return sp_buf_str(buf);
}

int sp_path_cmp(const char *a, const char *b)
{
	struct sp_strv *pa = sp_split(sp_path_pure(a), "/"), *pb = sp_split(sp_path_pure(b), "/");
	size_t i;
	int c;

	for (i = 0; i < pa->len && i < pb->len; i++) {
		c = strcmp(pa->items[i], pb->items[i]);

		if (c)
			return c;
	}

	return (pa->len > pb->len) - (pa->len < pb->len);
}

/**
 * @brief sp_path_cmp() as a sort callback.
 *
 * @param a    First path.
 * @param b    Second path.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int path_cmp_cb(const void *a, const void *b, void *ctx)
{
	return sp_path_cmp(a, b);
}

void sp_path_sort(struct sp_strv *paths)
{
	struct sp_vec *v = sp_vec_new();
	size_t i;

	for (i = 0; i < paths->len; i++)
		sp_vec_push(v, (void *)paths->items[i]);

	sp_vec_sort(v, path_cmp_cb, NULL);

	for (i = 0; i < paths->len; i++)
		paths->items[i] = v->items[i];
}

/** Kinds of element of a compiled shell pattern. */

enum tok_kind {
	TOK_LIT,	/**< One given character. */
	TOK_ANY,	/**< "?": any one character. */
	TOK_STAR,	/**< "*": any run of characters. */
	TOK_SET,	/**< "[...]": one character of a set. */
	TOK_NEVER,	/**< An empty set: matches nothing. */
};

/** One element of a compiled shell pattern. */

struct tok {
	enum tok_kind kind;
	uint32_t cp;		/**< The character of a TOK_LIT. */
	bool negate;		/**< TOK_SET: match what is not in the set. */
	uint32_t *chars;	/**< TOK_SET: single members. */
	size_t nchars;
	uint32_t *ranges;	/**< TOK_SET: low, high pairs. */
	size_t nranges;
};

/** A compiled shell pattern. */

struct pat {
	struct tok *toks;
	size_t len;
	size_t cap;
};

/** A run of code points. */

struct cps {
	uint32_t *v;
	size_t len;
};

/**
 * @brief Decodes a string into code points.
 *
 * @param s  UTF-8 string.
 * @return Its code points.
 */

static struct cps cps_decode(const char *s)
{
	struct cps out;
	const char *p = nn(s);

	out.v = sp_alloc_atomic((strlen(p) + 1) * sizeof(uint32_t));
	out.len = 0;

	while (*p)
		out.v[out.len++] = sp_utf8_next(&p);

	return out;
}

/**
 * @brief Appends an element to a compiled pattern.
 *
 * @param pat   Pattern being built.
 * @param kind  Kind of the element.
 * @param cp    Character of a TOK_LIT.
 * @return The new element.
 */

static struct tok *pat_add(struct pat *pat, enum tok_kind kind, uint32_t cp)
{
	struct tok *tok;

	if (pat->len == pat->cap) {
		pat->cap = pat->cap ? pat->cap * 2 : 16;
		pat->toks = sp_realloc(pat->toks, pat->cap * sizeof(*pat->toks));
	}

	tok = &pat->toks[pat->len++];
	memset(tok, 0, sizeof(*tok));
	tok->kind = kind;
	tok->cp = cp;

	return tok;
}

/**
 * @brief Compiles the inside of a "[...]" into a set element.
 *
 * A "-" between two characters makes a range, a range whose ends are in the
 * wrong order is dropped together with its ends, and what is left decides:
 * nothing is a set that never matches, a lone "!" matches any character.
 *
 * @param pat    Pattern being built.
 * @param stuff  Characters between the brackets.
 * @param n      Their number.
 */

static void pat_add_set(struct pat *pat, const uint32_t *stuff, size_t n)
{
	struct cps *chunks = sp_alloc((n + 1) * sizeof(*chunks));
	size_t nchunks = 0, i = 0, k, c, total = 0, skip;
	struct tok *tok;
	bool has_hyphen = false;

	for (k = 0; k < n; k++)
		if (stuff[k] == '-')
			has_hyphen = true;

	if (!has_hyphen) {
		chunks[nchunks].v = (uint32_t *)stuff;
		chunks[nchunks++].len = n;
	} else {
		k = stuff[0] == '!' ? 2 : 1;

		for (;;) {
			while (k < n && stuff[k] != '-')
				k++;

			if (k >= n)
				break;

			chunks[nchunks].v = (uint32_t *)stuff + i;
			chunks[nchunks++].len = k - i;
			i = k + 1;
			k += 3;
		}

		if (i < n) {
			chunks[nchunks].v = (uint32_t *)stuff + i;
			chunks[nchunks++].len = n - i;
		} else {
			/* A final "-" is a member, not the start of a range. */

			chunks[nchunks - 1].len++;
		}

		for (k = nchunks - 1; k > 0; k--) {
			struct cps *lo = &chunks[k - 1], *hi = &chunks[k];
			uint32_t *merged;

			if (lo->v[lo->len - 1] <= hi->v[0])
				continue;

			merged = sp_alloc_atomic((lo->len + hi->len) * sizeof(uint32_t));
			memcpy(merged, lo->v, (lo->len - 1) * sizeof(uint32_t));
			memcpy(merged + lo->len - 1, hi->v + 1, (hi->len - 1) * sizeof(uint32_t));
			lo->v = merged;
			lo->len = lo->len + hi->len - 2;
			memmove(hi, hi + 1, (nchunks - k - 1) * sizeof(*chunks));
			nchunks--;
		}
	}

	for (c = 0; c < nchunks; c++)
		total += chunks[c].len;

	if (total == 0) {
		pat_add(pat, TOK_NEVER, 0);
		return;
	}

	if (total == 1 && chunks[0].v[0] == '!') {
		pat_add(pat, TOK_ANY, 0);
		return;
	}

	tok = pat_add(pat, TOK_SET, 0);
	tok->negate = chunks[0].len && chunks[0].v[0] == '!';
	tok->chars = sp_alloc_atomic((total + 1) * sizeof(uint32_t));
	tok->ranges = sp_alloc_atomic((nchunks + 1) * 2 * sizeof(uint32_t));

	for (c = 0; c < nchunks; c++) {
		skip = (c == 0 && tok->negate) ? 1 : 0;

		for (k = skip; k < chunks[c].len; k++)
			tok->chars[tok->nchars++] = chunks[c].v[k];

		if (c > 0) {
			tok->ranges[2 * tok->nranges] = chunks[c - 1].v[chunks[c - 1].len - 1];
			tok->ranges[2 * tok->nranges + 1] = chunks[c].v[0];
			tok->nranges++;
		}
	}
}

/**
 * @brief Compiles a shell pattern, appending to pat.
 *
 * @param pat      Pattern being built.
 * @param pattern  Code points of the shell pattern.
 * @param n        Their number.
 */

static void pat_compile(struct pat *pat, const uint32_t *pattern, size_t n)
{
	size_t i = 0, j;

	while (i < n) {
		uint32_t c = pattern[i++];

		if (c == '*') {
			if (!pat->len || pat->toks[pat->len - 1].kind != TOK_STAR)
				pat_add(pat, TOK_STAR, 0);
		} else if (c == '?') {
			pat_add(pat, TOK_ANY, 0);
		} else if (c == '[') {
			j = i;

			if (j < n && pattern[j] == '!')
				j++;

			if (j < n && pattern[j] == ']')
				j++;

			while (j < n && pattern[j] != ']')
				j++;

			if (j >= n) {
				pat_add(pat, TOK_LIT, '[');
			} else {
				pat_add_set(pat, pattern + i, j - i);
				i = j + 1;
			}
		} else {
			pat_add(pat, TOK_LIT, c);
		}
	}
}

/** State of one match of a compiled pattern against a text. */

struct matcher {
	const struct pat *pat;
	const uint32_t *text;
	size_t n;
	bool dotall;		/**< "?" and "*" also match a newline. */
	uint8_t *failed;	/**< Per (element, offset): known not to match. */
};

/**
 * @brief Whether a character belongs to a set element.
 *
 * @param tok  A TOK_SET.
 * @param cp   Character to test.
 * @return true when the element matches the character.
 */

static bool set_has(const struct tok *tok, uint32_t cp)
{
	bool in = false;
	size_t i;

	for (i = 0; i < tok->nchars && !in; i++)
		in = tok->chars[i] == cp;

	for (i = 0; i < tok->nranges && !in; i++)
		in = cp >= tok->ranges[2 * i] && cp <= tok->ranges[2 * i + 1];

	return in != tok->negate;
}

/**
 * @brief Matches the pattern from element pi against the text from offset ti.
 *
 * @param m   Match state.
 * @param pi  Index of the first element to match.
 * @param ti  Offset in the text.
 * @return true when the rest of the pattern matches the rest of the text.
 */

static bool match_at(struct matcher *m, size_t pi, size_t ti)
{
	const struct tok *tok;
	size_t slot, k;

	for (; pi < m->pat->len; pi++, ti++) {
		tok = &m->pat->toks[pi];

		if (tok->kind == TOK_STAR)
			break;

		if (ti >= m->n || tok->kind == TOK_NEVER)
			return false;

		if (tok->kind == TOK_LIT && tok->cp != m->text[ti])
			return false;

		if (tok->kind == TOK_ANY && !m->dotall && m->text[ti] == '\n')
			return false;

		if (tok->kind == TOK_SET && !set_has(tok, m->text[ti]))
			return false;
	}

	if (pi == m->pat->len)
		return ti == m->n;

	slot = pi * (m->n + 1) + ti;

	if (m->failed[slot])
		return false;

	for (k = ti;; k++) {
		if (match_at(m, pi + 1, k))
			return true;

		if (k >= m->n || (!m->dotall && m->text[k] == '\n'))
			break;
	}

	m->failed[slot] = 1;

	return false;
}

/**
 * @brief Matches a compiled pattern against the text from an offset to its end.
 *
 * @param pat     Compiled pattern.
 * @param text    Text.
 * @param start   Offset where the match must start.
 * @param dotall  "?" and "*" also match a newline.
 * @return true on a match.
 */

static bool pat_match(const struct pat *pat, const struct cps *text, size_t start, bool dotall)
{
	struct matcher m;

	m.pat = pat;
	m.text = text->v;
	m.n = text->len;
	m.dotall = dotall;
	m.failed = sp_alloc_atomic((pat->len + 1) * (text->len + 1));

	return match_at(&m, 0, start);
}

bool sp_fnmatchcase(const char *name, const char *pattern)
{
	struct cps text = cps_decode(name), source = cps_decode(pattern);
	struct pat pat = { NULL, 0, 0 };

	pat_compile(&pat, source.v, source.len);

	return pat_match(&pat, &text, 0, true);
}

bool sp_fnmatch(const char *name, const char *pattern)
{
	return sp_fnmatchcase(name, pattern);
}

struct sp_strv *sp_fnmatch_filter(const struct sp_strv *names, const char *pattern)
{
	struct cps source = cps_decode(pattern), text;
	struct pat pat = { NULL, 0, 0 };
	struct sp_strv *out = sp_strv_new();
	size_t i;

	pat_compile(&pat, source.v, source.len);

	for (i = 0; names && i < names->len; i++) {
		text = cps_decode(names->items[i]);

		if (pat_match(&pat, &text, 0, true))
			sp_strv_push(out, names->items[i]);
	}

	return out;
}

/**
 * @brief Code points of a path with "/" and newline exchanged.
 *
 * With one component per line, a wildcard that stops at a newline stays
 * inside its component.
 *
 * @param path  Path in normal form.
 * @return Its lines; empty for ".".
 */

static struct cps path_lines(const char *path)
{
	struct cps out = cps_decode(sp_streq(path, ".") ? "" : path);
	size_t i;

	for (i = 0; i < out.len; i++) {
		if (out.v[i] == '/')
			out.v[i] = '\n';
		else if (out.v[i] == '\n')
			out.v[i] = '/';
	}

	return out;
}

bool sp_path_match(const char *path, const char *pattern)
{
	struct pure pp = pure_parse(pattern);
	struct cps text = path_lines(sp_path_pure(path));
	struct cps source = path_lines(pure_format(pp.root, pp.tail, pp.tail->len));
	struct pat pat = { NULL, 0, 0 };
	size_t start = 0, end, i;

	if (!*pp.root && !pp.tail->len) {
		sp_raise(&ValueError, "empty pattern");

		return false;
	}

	while (start < source.len) {
		for (end = start; end < source.len && source.v[end] != '\n'; end++)
			;

		if (end - start == 1 && source.v[start] == '*') {
			/* A whole component: it may not be empty. */

			pat_add(&pat, TOK_ANY, 0);
			pat_add(&pat, TOK_STAR, 0);
		} else {
			pat_compile(&pat, source.v + start, end - start);
		}

		if (end < source.len)
			pat_add(&pat, TOK_LIT, '\n');

		start = end + 1;
	}

	if (*pp.root)
		return pat_match(&pat, &text, 0, false);

	for (i = 0; i <= text.len; i++)
		if ((i == 0 || text.v[i - 1] == '\n') && pat_match(&pat, &text, i, false))
			return true;

	return false;
}


/**
 * @brief Fills a struct sp_stat from what the system returned.
 *
 * @param st   Result of stat(), lstat() or fstat().
 * @param out  Receives the converted result.
 */

static void stat_convert(const struct stat *st, struct sp_stat *out)
{
	out->size = (int64_t)st->st_size;
	out->mtime = (double)st->st_mtim.tv_sec + (double)st->st_mtim.tv_nsec * 1e-9;
	out->atime = (double)st->st_atim.tv_sec + (double)st->st_atim.tv_nsec * 1e-9;
	out->ctime = (double)st->st_ctim.tv_sec + (double)st->st_ctim.tv_nsec * 1e-9;
	out->mtime_ns = (int64_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec;
	out->atime_ns = (int64_t)st->st_atim.tv_sec * 1000000000 + st->st_atim.tv_nsec;
	out->ctime_ns = (int64_t)st->st_ctim.tv_sec * 1000000000 + st->st_ctim.tv_nsec;
	out->mode = st->st_mode;
	out->uid = st->st_uid;
	out->gid = st->st_gid;
	out->ino = st->st_ino;
	out->dev = st->st_dev;
	out->nlink = st->st_nlink;
}

bool sp_fs_exists(const char *path)
{
	struct stat st;

	return stat(nn(path), &st) == 0;
}

bool sp_fs_lexists(const char *path)
{
	struct stat st;

	return lstat(nn(path), &st) == 0;
}

bool sp_fs_is_file(const char *path)
{
	struct stat st;

	return stat(nn(path), &st) == 0 && S_ISREG(st.st_mode);
}

bool sp_fs_is_dir(const char *path)
{
	struct stat st;

	return stat(nn(path), &st) == 0 && S_ISDIR(st.st_mode);
}

bool sp_fs_is_link(const char *path)
{
	struct stat st;

	return lstat(nn(path), &st) == 0 && S_ISLNK(st.st_mode);
}

bool sp_fs_samefile(const char *a, const char *b)
{
	struct stat sa, sb;

	if (stat(nn(a), &sa) < 0) {
		sp_raise_errno(errno, nn(a));

		return false;
	}

	if (stat(nn(b), &sb) < 0) {
		sp_raise_errno(errno, nn(b));

		return false;
	}

	return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

bool sp_fs_access(const char *path, int mode)
{
	return access(nn(path), mode) == 0;
}

int sp_fs_stat(const char *path, struct sp_stat *out)
{
	struct stat st;

	if (stat(nn(path), &st) < 0)
		return fail(errno, nn(path));

	stat_convert(&st, out);

	return 0;
}

int sp_fs_lstat(const char *path, struct sp_stat *out)
{
	struct stat st;

	if (lstat(nn(path), &st) < 0)
		return fail(errno, nn(path));

	stat_convert(&st, out);

	return 0;
}

int64_t sp_fs_getsize(const char *path)
{
	struct sp_stat st;

	if (sp_fs_stat(path, &st) < 0)
		return -1;

	return st.size;
}

double sp_fs_getmtime(const char *path)
{
	struct sp_stat st;

	if (sp_fs_stat(path, &st) < 0)
		return -1;

	return st.mtime;
}

/**
 * @brief Length of the UTF-8 sequence at an offset, or where it goes wrong.
 *
 * Follows the strict decoder: overlong forms, surrogates and code points
 * above U+10FFFF are malformed, and the malformed range stops before the
 * first byte that cannot continue the sequence.
 *
 * @param s       Bytes.
 * @param n       Number of bytes.
 * @param i       Offset of the sequence.
 * @param len     Receives the length of the valid sequence, or of the
 *                malformed range.
 * @param reason  Receives why the range is malformed.
 * @return true for a valid sequence.
 */

static bool utf8_at(const uint8_t *s, size_t n, size_t i, size_t *len, const char **reason)
{
	uint8_t c = s[i], lo = 0x80, hi = 0xBF;
	size_t need, k;

	if (c < 0x80) {
		*len = 1;

		return true;
	}

	if (c < 0xC2 || c > 0xF4) {
		*len = 1;
		*reason = "invalid start byte";

		return false;
	}

	need = c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;

	if (c == 0xE0)
		lo = 0xA0;
	else if (c == 0xED)
		hi = 0x9F;
	else if (c == 0xF0)
		lo = 0x90;
	else if (c == 0xF4)
		hi = 0x8F;

	for (k = 1; k < need; k++) {
		if (i + k >= n) {
			*len = k;
			*reason = "unexpected end of data";

			return false;
		}

		if (s[i + k] < lo || s[i + k] > hi) {
			*len = k;
			*reason = "invalid continuation byte";

			return false;
		}

		lo = 0x80;
		hi = 0xBF;
	}

	*len = need;

	return true;
}

/**
 * @brief Decodes UTF-8 bytes into text, translating newlines.
 *
 * @param data          Bytes.
 * @param n             Number of bytes.
 * @param errors        Treatment of malformed sequences.
 * @param raw_newlines  Keep "\r" as it is.
 * @param max_chars     Stop after this many characters; negative for no limit.
 * @return The text; NULL with a pending error.
 */

static char *decode_text(const uint8_t *data, size_t n, enum sp_decode errors, bool raw_newlines,
			 int64_t max_chars)
{
	struct sp_buf *buf = sp_buf_new();
	const char *reason = NULL;
	int64_t chars = 0;
	size_t i = 0, len;

	while (i < n && (max_chars < 0 || chars < max_chars)) {
		bool valid = utf8_at(data, n, i, &len, &reason);

		if (valid && data[i] == 0 && (errors == SP_DECODE_REPLACE || errors == SP_DECODE_IGNORE)) {
			valid = false;
			len = 1;
		}

		if (!valid) {
			if (errors == SP_DECODE_STRICT) {
				sp_val *info = spv_dict_of("start", spv_int((int64_t)i),
							   "end", spv_int((int64_t)(i + len)),
							   "reason", spv_str(reason), NULL);

				if (len == 1)
					return sp_raise_with(&UnicodeDecodeError, info,
							     "'utf-8' codec can't decode byte 0x%02x in "
							     "position %zu: %s", data[i], i, reason);

				return sp_raise_with(&UnicodeDecodeError, info,
						     "'utf-8' codec can't decode bytes in position "
						     "%zu-%zu: %s", i, i + len - 1, reason);
			}

			if (errors == SP_DECODE_REPLACE) {
				sp_buf_add(buf, "\xEF\xBF\xBD");
				chars++;
			} else if (errors == SP_DECODE_RAW) {
				sp_buf_addn(buf, (const char *)data + i, len);
				chars += (int64_t)len;
			}

			i += len;
			continue;
		}

		if (data[i] == '\r' && !raw_newlines) {
			sp_buf_addc(buf, '\n');

			if (i + 1 < n && data[i + 1] == '\n')
				i++;
		} else {
			sp_buf_addn(buf, (const char *)data + i, len);
		}

		i += len;
		chars++;
	}

	return sp_buf_str(buf);
}

/**
 * @brief Reads at most limit bytes of a file.
 *
 * @param path   File to read.
 * @param limit  Maximum number of bytes; negative for the whole file.
 * @return The content, followed by an uncounted NUL; NULL with a pending error.
 */

static struct sp_bytes *read_file(const char *path, int64_t limit)
{
	struct sp_bytes *out;
	struct stat st;
	int fd;

	path = nn(path);
	fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return sp_raise_errno(errno, path);

	if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
		close(fd);

		return sp_raise_errno(EISDIR, path);
	}

	if (limit < 0) {
		out = sp_fd_read_all(fd);
	} else {
		uint8_t *buf = sp_alloc_atomic((size_t)limit + 1);
		size_t got = 0;
		ssize_t r = 1;

		while (got < (size_t)limit && (r = sp_fd_read(fd, buf + got, (size_t)limit - got)) > 0)
			got += (size_t)r;

		out = NULL;

		if (r >= 0) {
			out = SP_NEW(struct sp_bytes);
			out->data = buf;
			out->len = got;
		}
	}

	if (!out) {
		struct sp_err_state *saved = sp_err_fetch();

		close(fd);
		sp_err_restore(saved);

		return NULL;
	}

	close(fd);

	return out;
}

char *sp_fs_read_text(const char *path)
{
	return sp_fs_read_text_ex(path, SP_DECODE_STRICT, false);
}

char *sp_fs_read_text_ex(const char *path, enum sp_decode errors, bool raw_newlines)
{
	struct sp_bytes *data = read_file(path, -1);

	if (!data)
		return NULL;

	return decode_text(data->data, data->len, errors, raw_newlines, -1);
}

char *sp_fs_read_text_limit(const char *path, int64_t max_chars, enum sp_decode errors)
{
	struct sp_bytes *data;

	if (max_chars < 0)
		return sp_fs_read_text_ex(path, errors, false);

	/* Four bytes per character at most, and one more to see a "\r\n" whole. */

	data = read_file(path, max_chars * 4 + 1);

	if (!data)
		return NULL;

	return decode_text(data->data, data->len, errors, false, max_chars);
}

struct sp_bytes *sp_fs_read_bytes(const char *path)
{
	return read_file(path, -1);
}

struct sp_bytes *sp_fs_read_bytes_limit(const char *path, int64_t limit)
{
	return read_file(path, limit < 0 ? 0 : limit);
}

struct sp_strv *sp_fs_read_lines(const char *path, bool keepends)
{
	struct sp_strv *lines = sp_strv_new();
	const char *p, *nl;
	char *text = sp_fs_read_text(path);

	if (!text)
		return NULL;

	for (p = text; *p; p = nl + 1) {
		nl = strchr(p, '\n');

		if (!nl) {
			sp_strv_push(lines, p);
			break;
		}

		sp_strv_push(lines, sp_strndup(p, (size_t)(nl - p) + (keepends ? 1 : 0)));
	}

	return lines;
}

int sp_fs_write_file(const char *path, const void *data, size_t len, int flags, int mode)
{
	int fd = sp_fd_open(path, flags, mode);

	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, data, len) < 0) {
		struct sp_err_state *saved = sp_err_fetch();

		close(fd);
		sp_err_restore(saved);

		return -1;
	}

	return sp_fd_close(fd);
}

int sp_fs_write_text(const char *path, const char *text)
{
	return sp_fs_write_bytes(path, nn(text), strlen(nn(text)));
}

int sp_fs_write_bytes(const char *path, const void *data, size_t len)
{
	return sp_fs_write_file(path, data, len, O_WRONLY | O_CREAT | O_TRUNC, 0666);
}

int sp_fs_append_text(const char *path, const char *text)
{
	return sp_fs_write_file(path, nn(text), strlen(nn(text)), O_WRONLY | O_CREAT | O_APPEND,
				0666);
}

int sp_fs_write_atomic(const char *path, const void *data, size_t len,
		       const struct sp_atomic_opts *opts)
{
	struct sp_atomic_opts dflt = { 0 };
	struct sp_err_state *saved;
	char *dir, *tmp = NULL;
	int fd;

	if (!opts)
		opts = &dflt;

	dir = sp_path_dirname(path);
	fd = sp_fs_mkstemp(opts->prefix ? opts->prefix : ".tmp-", opts->suffix, *dir ? dir : ".",
			   &tmp);

	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, data, len) < 0 || sp_fd_fsync(fd) < 0 ||
	    sp_fd_chmod(fd, opts->mode ? opts->mode : 0600) < 0) {
		saved = sp_err_fetch();
		close(fd);
		unlink(tmp);
		sp_err_restore(saved);

		return -1;
	}

	if (sp_fd_close(fd) < 0 || sp_fs_replace(tmp, path) < 0) {
		saved = sp_err_fetch();
		unlink(tmp);
		sp_err_restore(saved);

		return -1;
	}

	if (opts->sync_dir)
		return sp_fs_fsync_dir(*dir ? dir : ".");

	return 0;
}

int sp_fs_write_text_atomic(const char *path, const char *text,
			    const struct sp_atomic_opts *opts)
{
	return sp_fs_write_atomic(path, nn(text), strlen(nn(text)), opts);
}

/**
 * @brief Translates a mode string into open() flags and an fdopen() mode.
 *
 * @param mode     Mode string.
 * @param flags    Receives the open() flags.
 * @param fmode    Receives the mode for fdopen().
 * @return 0, or -1 with a pending error.
 */

static int parse_mode(const char *mode, int *flags, const char **fmode)
{
	bool r = false, w = false, a = false, x = false, plus = false, b = false, t = false;
	const char *p;
	int kinds;

	for (p = nn(mode); *p; p++) {
		bool *seen = *p == 'r' ? &r : *p == 'w' ? &w : *p == 'a' ? &a : *p == 'x' ? &x :
			     *p == '+' ? &plus : *p == 'b' ? &b : *p == 't' ? &t : NULL;

		if (!seen || *seen)
			return SP_RAISE_INT(&ValueError, "invalid mode: %s", sp_repr(nn(mode)));

		*seen = true;
	}

	if (b && t)
		return SP_RAISE_INT(&ValueError, "can't have text and binary mode at once");

	kinds = r + w + a + x;

	if (kinds != 1)
		return SP_RAISE_INT(&ValueError,
				    "must have exactly one of create/read/write/append mode");

	if (r) {
		*flags = plus ? O_RDWR : O_RDONLY;
		*fmode = plus ? "r+" : "r";
	} else if (w) {
		*flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
		*fmode = plus ? "w+" : "w";
	} else if (a) {
		*flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
		*fmode = plus ? "a+" : "a";
	} else {
		*flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_EXCL;
		*fmode = plus ? "w+" : "w";
	}

	return 0;
}

FILE *sp_fs_open(const char *path, const char *mode)
{
	const char *fmode;
	struct stat st;
	FILE *stream;
	int flags, fd;

	if (parse_mode(mode, &flags, &fmode) < 0)
		return NULL;

	fd = sp_fd_open(path, flags, 0666);

	if (fd < 0)
		return NULL;

	if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
		close(fd);

		return sp_raise_errno(EISDIR, nn(path));
	}

	stream = sp_fd_fdopen(fd, fmode);

	if (!stream)
		close(fd);

	return stream;
}

int sp_fs_chmod(const char *path, int mode)
{
	if (chmod(nn(path), (mode_t)mode) < 0)
		return fail(errno, nn(path));

	return 0;
}

int sp_fs_touch(const char *path, int mode, bool exist_ok)
{
	int flags = O_CREAT | O_WRONLY, fd;

	if (exist_ok && utimensat(AT_FDCWD, nn(path), NULL, 0) == 0)
		return 0;

	if (!exist_ok)
		flags |= O_EXCL;

	fd = sp_fd_open(path, flags, mode ? mode : 0666);

	if (fd < 0)
		return -1;

	return sp_fd_close(fd);
}

int sp_fs_truncate(const char *path, int64_t size)
{
	if (truncate(nn(path), (off_t)size) < 0)
		return fail(errno, nn(path));

	return 0;
}

int sp_fd_open(const char *path, int flags, int mode)
{
	int fd;

	do {
		fd = open(nn(path), flags | O_CLOEXEC, (mode_t)mode);
	} while (fd < 0 && errno == EINTR && sp_check_interrupt() == 0);

	if (fd < 0 && !sp_err())
		return fail(errno, nn(path));

	return fd;
}

int sp_fd_close(int fd)
{
	if (close(fd) < 0 && errno != EINTR)
		return fail(errno, NULL);

	return 0;
}

ssize_t sp_fd_read(int fd, void *buf, size_t len)
{
	ssize_t n;

	for (;;) {
		n = read(fd, buf, len);

		if (n >= 0)
			return n;

		if (errno != EINTR)
			return fail(errno, NULL);

		if (sp_check_interrupt() < 0)
			return -1;
	}
}

struct sp_bytes *sp_fd_read_all(int fd)
{
	size_t cap = 65536, len = 0;
	uint8_t *buf = sp_alloc_atomic(cap + 1);
	struct sp_bytes *out;
	ssize_t n;

	for (;;) {
		if (len == cap) {
			cap *= 2;
			buf = sp_realloc(buf, cap + 1);
		}

		n = sp_fd_read(fd, buf + len, cap - len);

		if (n < 0)
			return NULL;

		if (n == 0)
			break;

		len += (size_t)n;
	}

	buf[len] = 0;
	out = SP_NEW(struct sp_bytes);
	out->data = buf;
	out->len = len;

	return out;
}

int sp_fd_write_all(int fd, const void *data, size_t len)
{
	const uint8_t *p = data;
	ssize_t n;

	while (len > 0) {
		n = write(fd, p, len);

		if (n < 0) {
			if (errno != EINTR)
				return fail(errno, NULL);

			if (sp_check_interrupt() < 0)
				return -1;

			continue;
		}

		p += n;
		len -= (size_t)n;
	}

	return 0;
}

int sp_fd_fsync(int fd)
{
	if (fsync(fd) < 0)
		return fail(errno, NULL);

	return 0;
}

int sp_fd_chmod(int fd, int mode)
{
	if (fchmod(fd, (mode_t)mode) < 0)
		return fail(errno, NULL);

	return 0;
}

int sp_fd_truncate(int fd, int64_t size)
{
	if (ftruncate(fd, (off_t)size) < 0)
		return fail(errno, NULL);

	return 0;
}

int sp_fd_stat(int fd, struct sp_stat *out)
{
	struct stat st;

	if (fstat(fd, &st) < 0)
		return fail(errno, NULL);

	stat_convert(&st, out);

	return 0;
}

FILE *sp_fd_fdopen(int fd, const char *mode)
{
	const char *fmode = nn(mode);
	int flags;
	FILE *stream;

	if (strchr(fmode, 'x') || strchr(fmode, 't') || strchr(fmode, 'b')) {
		if (parse_mode(fmode, &flags, &fmode) < 0)
			return NULL;
	}

	stream = fdopen(fd, fmode);

	if (!stream)
		return sp_raise_errno(errno, NULL);

	return stream;
}

int sp_fd_flock(int fd, int op)
{
	while (flock(fd, op) < 0) {
		if (errno != EINTR)
			return fail(errno, NULL);

		if (sp_check_interrupt() < 0)
			return -1;
	}

	return 0;
}

int sp_fd_lockf(int fd, int op)
{
	struct flock lk = { 0 };
	int cmd = (op & LOCK_NB) ? F_SETLK : F_SETLKW;

	switch (op & ~LOCK_NB) {
	case LOCK_UN:
		lk.l_type = F_UNLCK;
		break;
	case LOCK_SH:
		lk.l_type = F_RDLCK;
		break;
	case LOCK_EX:
		lk.l_type = F_WRLCK;
		break;
	default:
		return SP_RAISE_INT(&ValueError, "unrecognized lockf argument");
	}

	lk.l_whence = SEEK_SET;

	while (fcntl(fd, cmd, &lk) < 0) {
		if (errno != EINTR)
			return fail(errno, NULL);

		if (sp_check_interrupt() < 0)
			return -1;
	}

	return 0;
}

int sp_fs_fsync_dir(const char *path)
{
	int fd = sp_fd_open(path, O_RDONLY | O_DIRECTORY, 0);

	if (fd < 0)
		return -1;

	if (fsync(fd) < 0) {
		int err = errno;

		close(fd);

		return fail(err, NULL);
	}

	return sp_fd_close(fd);
}

/**
 * @brief Reads one byte from a stream, restarting after signals.
 *
 * @param stream  Stream to read.
 * @param err     Set to true when the read failed; a pending error is recorded.
 * @return The byte, or EOF at end of file and on error.
 */

static int read_byte(FILE *stream, bool *err)
{
	int c;

	for (;;) {
		errno = 0;
		c = getc(stream);

		if (c != EOF || !ferror(stream))
			return c;

		if (errno != EINTR) {
			*err = true;
			sp_raise_errno(errno ? errno : EIO, NULL);

			return EOF;
		}

		clearerr(stream);

		if (sp_check_interrupt() < 0) {
			*err = true;

			return EOF;
		}
	}
}

char *sp_file_readline(FILE *stream)
{
	struct sp_buf *buf = sp_buf_new();
	bool err = false;
	int c;

	for (;;) {
		c = read_byte(stream, &err);

		if (err)
			return NULL;

		if (c == EOF)
			break;

		if (c == '\r') {
			c = read_byte(stream, &err);

			if (err)
				return NULL;

			if (c != '\n' && c != EOF)
				ungetc(c, stream);

			sp_buf_addc(buf, '\n');
			break;
		}

		sp_buf_addc(buf, (char)c);

		if (c == '\n')
			break;
	}

	if (!buf->len)
		return NULL;

	return sp_buf_str(buf);
}

struct sp_bytes *sp_file_read_all(FILE *stream)
{
	size_t cap = 65536, len = 0, n;
	uint8_t *buf = sp_alloc_atomic(cap + 1);
	struct sp_bytes *out;

	for (;;) {
		if (len == cap) {
			cap *= 2;
			buf = sp_realloc(buf, cap + 1);
		}

		n = fread(buf + len, 1, cap - len, stream);
		len += n;

		if (n > 0)
			continue;

		if (feof(stream))
			break;

		if (ferror(stream)) {
			if (errno != EINTR)
				return sp_raise_errno(errno ? errno : EIO, NULL);

			clearerr(stream);

			if (sp_check_interrupt() < 0)
				return NULL;
		}
	}

	buf[len] = 0;
	out = SP_NEW(struct sp_bytes);
	out->data = buf;
	out->len = len;

	return out;
}

char *sp_stdin_read(void)
{
	struct sp_bytes *data = sp_file_read_all(stdin);

	if (!data)
		return NULL;

	return decode_text(data->data, data->len, SP_DECODE_STRICT, false, -1);
}

int sp_file_write(FILE *stream, const char *text)
{
	size_t n = strlen(nn(text));

	if (n && fwrite(nn(text), 1, n, stream) != n)
		return fail(errno ? errno : EIO, NULL);

	return 0;
}

int sp_file_flush(FILE *stream)
{
	if (fflush(stream) != 0)
		return fail(errno, NULL);

	return 0;
}

int sp_file_sync(FILE *stream)
{
	if (sp_file_flush(stream) < 0)
		return -1;

	return sp_fd_fsync(fileno(stream));
}

int sp_file_close(FILE *stream)
{
	if (fclose(stream) != 0)
		return fail(errno, NULL);

	return 0;
}

void sp_print(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stdout, fmt, ap);
	va_end(ap);
	fputc('\n', stdout);
}

void sp_eprint(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

int sp_fs_mkdir(const char *path, int mode, bool parents, bool exist_ok)
{
	const char *shown = sp_path_pure(path);
	char *parent;
	int err;

	if (mkdir(nn(path), (mode_t)(mode ? mode : 0777)) == 0)
		return 0;

	err = errno;

	if (err == ENOENT) {
		parent = sp_path_parent(path);

		if (!parents || sp_streq(parent, shown))
			return fail(err, shown);

		if (sp_fs_mkdir(parent, 0777, true, true) < 0)
			return -1;

		return sp_fs_mkdir(path, mode, false, exist_ok);
	}

	if (!exist_ok || !sp_fs_is_dir(path))
		return fail(err, shown);

	return 0;
}

int sp_fs_makedirs(const char *path, int mode, bool exist_ok)
{
	char *head, *tail;
	int err;

	sp_path_split(path, &head, &tail);

	if (!*tail)
		sp_path_split(head, &head, &tail);

	if (*head && *tail && !sp_fs_exists(head)) {
		if (sp_fs_makedirs(head, 0777, exist_ok) < 0) {
			if (!sp_err_is(&FileExistsError))
				return -1;

			sp_err_clear();
		}

		if (sp_streq(tail, "."))
			return 0;
	}

	if (mkdir(nn(path), (mode_t)(mode ? mode : 0777)) == 0)
		return 0;

	err = errno;

	if (!exist_ok || !sp_fs_is_dir(path))
		return fail(err, nn(path));

	return 0;
}

/**
 * @brief Opens a directory for listing.
 *
 * @param path  Directory; NULL or "" is the current one.
 * @return The stream; NULL with a pending error.
 */

static DIR *open_dir(const char *path)
{
	const char *p = (path && *path) ? path : ".";
	DIR *dir = opendir(p);

	if (!dir)
		return sp_raise_errno(errno, nn(path));

	return dir;
}

/**
 * @brief Whether a directory entry name is "." or "..".
 *
 * @param name  Entry name.
 * @return true for the two names a listing leaves out.
 */

static bool is_dot(const char *name)
{
	return name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]));
}

struct sp_strv *sp_fs_listdir(const char *path)
{
	struct sp_strv *names = sp_strv_new();
	struct dirent *de;
	DIR *dir = open_dir(path);

	if (!dir)
		return NULL;

	while ((de = readdir(dir)))
		if (!is_dot(de->d_name))
			sp_strv_push(names, sp_strdup(de->d_name));

	closedir(dir);

	return names;
}

/**
 * @brief Path of a child entry the way a path object builds it.
 *
 * @param parent  Parent in the form of sp_path_pure().
 * @param name    Name of the entry.
 * @return The child path.
 */

static char *child_path(const char *parent, const char *name)
{
	if (sp_streq(parent, "."))
		return sp_strdup(name);

	if (sp_endswith(parent, "/"))
		return sp_cat(parent, name, NULL);

	return sp_cat(parent, "/", name, NULL);
}

struct sp_strv *sp_fs_iterdir(const char *path)
{
	struct sp_strv *names = sp_fs_listdir(path), *out = sp_strv_new();
	char *base = sp_path_pure(path);
	size_t i;

	if (!names)
		return NULL;

	for (i = 0; i < names->len; i++)
		sp_strv_push(out, child_path(base, names->items[i]));

	return out;
}

struct sp_vec *sp_fs_scandir(const char *path)
{
	struct sp_vec *entries = sp_vec_new();
	const char *base = (path && *path) ? path : ".";
	struct dirent *de;
	DIR *dir = open_dir(path);

	if (!dir)
		return NULL;

	while ((de = readdir(dir))) {
		struct sp_dirent *e;
		unsigned char type = de->d_type;

		if (is_dot(de->d_name))
			continue;

		e = SP_NEW(struct sp_dirent);
		e->name = sp_strdup(de->d_name);
		e->path = sp_path_join(base, e->name, NULL);
		e->ino = de->d_ino;

		if (type == DT_UNKNOWN) {
			struct stat st;

			if (lstat(e->path, &st) == 0)
				type = S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG :
				       S_ISLNK(st.st_mode) ? DT_LNK : DT_UNKNOWN;
		}

		e->is_dir = type == DT_DIR;
		e->is_file = type == DT_REG;
		e->is_symlink = type == DT_LNK;
		sp_vec_push(entries, e);
	}

	closedir(dir);

	return entries;
}

bool sp_dirent_is_dir(const struct sp_dirent *entry, bool follow)
{
	if (entry->is_symlink && follow)
		return sp_fs_is_dir(entry->path);

	return entry->is_dir;
}

bool sp_dirent_is_file(const struct sp_dirent *entry, bool follow)
{
	if (entry->is_symlink && follow)
		return sp_fs_is_file(entry->path);

	return entry->is_file;
}

int sp_dirent_stat(const struct sp_dirent *entry, bool follow, struct sp_stat *out)
{
	return follow ? sp_fs_stat(entry->path, out) : sp_fs_lstat(entry->path, out);
}

int sp_fs_walk_each(const char *top, bool followlinks, sp_walk_fn visit, void *ctx)
{
	struct sp_strv *stack = sp_strv_of(nn(top), NULL);

	while (stack->len) {
		const char *dirpath = sp_strv_pop(stack, -1);
		struct sp_walk_entry *entry;
		struct sp_vec *entries;
		size_t i;
		int rc;

		if (sp_check_interrupt() < 0)
			return -1;

		entries = sp_fs_scandir(dirpath);

		if (!entries) {
			sp_err_clear();
			continue;
		}

		entry = SP_NEW(struct sp_walk_entry);
		entry->dirpath = dirpath;
		entry->dirnames = sp_strv_new();
		entry->filenames = sp_strv_new();

		for (i = 0; i < entries->len; i++) {
			struct sp_dirent *e = entries->items[i];

			if (sp_dirent_is_dir(e, true))
				sp_strv_push(entry->dirnames, e->name);
			else
				sp_strv_push(entry->filenames, e->name);
		}

		rc = visit(ctx, entry);

		if (rc < 0)
			return -1;

		if (rc > 0)
			return 0;

		for (i = entry->dirnames->len; i > 0; i--) {
			char *sub = sp_path_join(dirpath, entry->dirnames->items[i - 1], NULL);

			if (followlinks || !sp_fs_is_link(sub))
				sp_strv_push(stack, sub);
		}
	}

	return 0;
}

/** Context of the walks that collect their entries. */

struct walk_collect {
	struct sp_vec *out;		/**< struct sp_walk_entry * visited so far. */
	const struct sp_set *skip;	/**< Directory names to prune, or NULL. */
};

/**
 * @brief Records a visited directory after pruning its sub-directories.
 *
 * @param ctx    A struct walk_collect.
 * @param entry  Directory being visited.
 * @return Always 0.
 */

static int walk_collect_cb(void *ctx, struct sp_walk_entry *entry)
{
	struct walk_collect *wc = ctx;
	struct sp_strv *kept;
	size_t i;

	if (wc->skip) {
		kept = sp_strv_new();

		for (i = 0; i < entry->dirnames->len; i++)
			if (!sp_set_has(wc->skip, entry->dirnames->items[i]))
				sp_strv_push(kept, entry->dirnames->items[i]);

		entry->dirnames = kept;
	}

	sp_vec_push(wc->out, entry);

	return 0;
}

struct sp_vec *sp_fs_walk(const char *top, bool followlinks)
{
	return sp_fs_walk_skip(top, followlinks, NULL);
}

struct sp_vec *sp_fs_walk_skip(const char *top, bool followlinks, const struct sp_set *skip)
{
	struct walk_collect wc = { sp_vec_new(), skip };

	if (sp_fs_walk_each(top, followlinks, walk_collect_cb, &wc) < 0)
		return NULL;

	return wc.out;
}

int sp_fs_rmdir(const char *path)
{
	if (rmdir(nn(path)) < 0)
		return fail(errno, nn(path));

	return 0;
}

/**
 * @brief Removes the content of a directory, then the directory itself.
 *
 * @param path           Directory, known not to be a symbolic link.
 * @param ignore_errors  Go on after failures and never raise.
 * @return 0, or -1 with a pending error.
 */

static int rmtree_dir(const char *path, bool ignore_errors)
{
	struct sp_vec *entries = sp_fs_scandir(path);
	size_t i;

	if (!entries) {
		if (!ignore_errors)
			return -1;

		sp_err_clear();
	}

	for (i = 0; entries && i < entries->len; i++) {
		struct sp_dirent *e = entries->items[i];
		int rc;

		if (e->is_dir)
			rc = rmtree_dir(e->path, ignore_errors);
		else
			rc = unlink(e->path) < 0 ? fail(errno, e->path) : 0;

		if (rc < 0) {
			if (!ignore_errors)
				return -1;

			sp_err_clear();
		}
	}

	if (rmdir(path) < 0) {
		if (ignore_errors)
			return 0;

		return fail(errno, path);
	}

	return 0;
}

int sp_fs_rmtree(const char *path, bool ignore_errors)
{
	struct stat st;

	path = nn(path);

	if (lstat(path, &st) < 0) {
		if (ignore_errors)
			return 0;

		return fail(errno, path);
	}

	if (S_ISLNK(st.st_mode)) {
		if (ignore_errors)
			return 0;

		return SP_RAISE_INT(&OSError, "Cannot call rmtree on a symbolic link");
	}

	if (!S_ISDIR(st.st_mode)) {
		if (ignore_errors)
			return 0;

		return fail(ENOTDIR, path);
	}

	if (rmtree_dir(path, ignore_errors) < 0) {
		if (ignore_errors) {
			sp_err_clear();

			return 0;
		}

		return -1;
	}

	return 0;
}

int sp_fs_remove(const char *path)
{
	if (unlink(nn(path)) < 0)
		return fail(errno, nn(path));

	return 0;
}

int sp_fs_unlink(const char *path, bool missing_ok)
{
	if (unlink(nn(path)) == 0 || (missing_ok && errno == ENOENT))
		return 0;

	return fail(errno, sp_path_pure(path));
}

int sp_fs_rename(const char *src, const char *dst)
{
	if (rename(nn(src), nn(dst)) < 0)
		return raise_errno2(errno, nn(src), nn(dst));

	return 0;
}

int sp_fs_replace(const char *src, const char *dst)
{
	return sp_fs_rename(src, dst);
}

/**
 * @brief Copies the bytes of an open file to another.
 *
 * @param in   Source descriptor.
 * @param out  Destination descriptor.
 * @param src  Source path, for messages.
 * @param dst  Destination path, for messages.
 * @return 0, or -1 with a pending error.
 */

static int copy_fd(int in, int out, const char *src, const char *dst)
{
	char buf[65536];
	ssize_t n;

	for (;;) {
		n = read(in, buf, sizeof(buf));

		if (n < 0) {
			if (errno == EINTR) {
				if (sp_check_interrupt() < 0)
					return -1;

				continue;
			}

			return fail(errno, src);
		}

		if (n == 0)
			return 0;

		if (sp_fd_write_all(out, buf, (size_t)n) < 0)
			return -1;
	}
}

int sp_fs_copyfile(const char *src, const char *dst)
{
	struct stat sa, sb;
	int in, out, rc;

	src = nn(src);
	dst = nn(dst);

	if (stat(src, &sa) == 0 && stat(dst, &sb) == 0 && sa.st_dev == sb.st_dev &&
	    sa.st_ino == sb.st_ino)
		return SP_RAISE_INT(&SameFileError, "%s and %s are the same file", sp_repr(src),
				    sp_repr(dst));

	in = open(src, O_RDONLY | O_CLOEXEC);

	if (in < 0)
		return fail(errno, src);

	if (fstat(in, &sa) == 0 && S_ISDIR(sa.st_mode)) {
		close(in);

		return fail(EISDIR, src);
	}

	out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);

	if (out < 0) {
		int err = errno;

		close(in);

		return fail(err, dst);
	}

	rc = copy_fd(in, out, src, dst);
	close(in);

	if (close(out) < 0 && rc == 0)
		return fail(errno, dst);

	return rc;
}

/**
 * @brief Destination of a file copy: inside dst when it is a directory.
 *
 * @param src  Source file.
 * @param dst  Destination file or directory.
 * @return The path that will be written.
 */

static char *copy_target(const char *src, const char *dst)
{
	if (sp_fs_is_dir(dst))
		return sp_path_join(nn(dst), sp_path_basename(src), NULL);

	return sp_strdup(nn(dst));
}

/**
 * @brief Copies the permission bits of a file to another.
 *
 * @param src  Source file.
 * @param dst  Destination file.
 * @return 0, or -1 with a pending error.
 */

static int copy_mode(const char *src, const char *dst)
{
	struct stat st;

	if (stat(src, &st) < 0)
		return fail(errno, src);

	if (chmod(dst, st.st_mode & 07777) < 0)
		return fail(errno, dst);

	return 0;
}

/**
 * @brief Copies the extended attributes of a file, as far as they can be.
 *
 * @param src     Source path.
 * @param dst     Destination path.
 * @param follow  Look through symbolic links.
 * @return 0, or -1 with a pending error.
 */

static int copy_xattrs(const char *src, const char *dst, bool follow)
{
	ssize_t n = follow ? listxattr(src, NULL, 0) : llistxattr(src, NULL, 0);
	char *names, *name;

	if (n <= 0)
		return 0;

	names = sp_alloc_atomic((size_t)n + 1);
	n = follow ? listxattr(src, names, (size_t)n) : llistxattr(src, names, (size_t)n);

	for (name = names; n > 0 && name < names + n; name += strlen(name) + 1) {
		ssize_t vlen = follow ? getxattr(src, name, NULL, 0) : lgetxattr(src, name, NULL, 0);
		char *value;
		int rc;

		if (vlen < 0)
			continue;

		value = sp_alloc_atomic((size_t)vlen + 1);
		vlen = follow ? getxattr(src, name, value, (size_t)vlen) :
				lgetxattr(src, name, value, (size_t)vlen);

		if (vlen < 0)
			continue;

		rc = follow ? setxattr(dst, name, value, (size_t)vlen, 0) :
			      lsetxattr(dst, name, value, (size_t)vlen, 0);

		if (rc < 0 && errno != EPERM && errno != ENOTSUP && errno != ENODATA &&
		    errno != EINVAL)
			return fail(errno, dst);
	}

	return 0;
}

/**
 * @brief Copies times, permission bits and extended attributes of a path.
 *
 * @param src     Source path.
 * @param dst     Destination path.
 * @param follow  Look through symbolic links.
 * @return 0, or -1 with a pending error.
 */

static int copy_stat(const char *src, const char *dst, bool follow)
{
	struct timespec times[2];
	struct stat st;
	int flag = follow ? 0 : AT_SYMLINK_NOFOLLOW;

	if ((follow ? stat(src, &st) : lstat(src, &st)) < 0)
		return fail(errno, src);

	times[0] = st.st_atim;
	times[1] = st.st_mtim;

	if (utimensat(AT_FDCWD, dst, times, flag) < 0)
		return fail(errno, dst);

	if (copy_xattrs(src, dst, follow) < 0)
		return -1;

	if (fchmodat(AT_FDCWD, dst, st.st_mode & 07777, flag) < 0 &&
	    !(errno == EOPNOTSUPP && !follow))
		return fail(errno, dst);

	return 0;
}

char *sp_fs_copy(const char *src, const char *dst)
{
	char *target = copy_target(src, dst);

	if (sp_fs_copyfile(src, target) < 0 || copy_mode(nn(src), target) < 0)
		return NULL;

	return target;
}

char *sp_fs_copy2(const char *src, const char *dst)
{
	char *target = copy_target(src, dst);

	if (sp_fs_copyfile(src, target) < 0 || copy_stat(nn(src), target, true) < 0)
		return NULL;

	return target;
}

/**
 * @brief Records an entry that could not be copied, as (src, dst, reason).
 *
 * @param errors  List of failures, extended in place.
 * @param src     Source path.
 * @param dst     Destination path.
 * @param reason  Text of the error.
 */

static void copy_error(sp_val *errors, const char *src, const char *dst, const char *reason)
{
	spv_append(errors, spv_list_of(3, spv_str(src), spv_str(dst), spv_str(reason)));
}

/**
 * @brief Formats the failures of a tree copy as the list of tuples prints.
 *
 * @param errors  List of [src, dst, reason] lists.
 * @return "[('a', 'b', 'reason'), ...]".
 */

static char *copy_errors_text(const sp_val *errors)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	sp_buf_addc(buf, '[');

	for (i = 0; i < spv_len(errors); i++) {
		const sp_val *e = spv_at(errors, (int64_t)i);

		sp_buf_addf(buf, "%s(%s, %s, %s)", i ? ", " : "",
			    sp_repr(spv_as_str(spv_at(e, 0))), sp_repr(spv_as_str(spv_at(e, 1))),
			    sp_repr(spv_as_str(spv_at(e, 2))));
	}

	sp_buf_addc(buf, ']');

	return sp_buf_str(buf);
}

/**
 * @brief Copies a tree, collecting the failures instead of stopping.
 *
 * @param src     Source directory.
 * @param dst     Destination directory.
 * @param opts    Options.
 * @param errors  List of failures, extended in place.
 * @return 0, or -1 with a pending error that ends the copy.
 */

static int copytree_rec(const char *src, const char *dst, const struct sp_copytree_opts *opts,
			sp_val *errors)
{
	struct sp_vec *entries = sp_fs_scandir(src);
	struct sp_strv *names = sp_strv_new(), *ignored = sp_strv_new();
	size_t i, k;

	if (!entries)
		return -1;

	for (i = 0; i < entries->len; i++)
		sp_strv_push(names, ((struct sp_dirent *)entries->items[i])->name);

	for (k = 0; opts->ignore && k < opts->ignore->len; k++)
		sp_strv_extend(ignored, sp_fnmatch_filter(names, opts->ignore->items[k]));

	if (sp_fs_makedirs(dst, 0777, opts->dirs_exist_ok) < 0)
		return -1;

	for (i = 0; i < entries->len; i++) {
		struct sp_dirent *e = entries->items[i];
		char *srcname = sp_path_join(src, e->name, NULL);
		char *dstname = sp_path_join(dst, e->name, NULL);
		int rc = 0;

		if (sp_strv_contains(ignored, e->name))
			continue;

		if (sp_check_interrupt() < 0)
			return -1;

		if (e->is_symlink) {
			char *linkto = sp_fs_readlink(srcname);

			if (!linkto) {
				rc = -1;
			} else if (opts->symlinks) {
				rc = sp_fs_symlink(linkto, dstname);

				if (rc == 0)
					rc = copy_stat(srcname, dstname, false);
			} else if (!sp_fs_exists(linkto) && opts->ignore_dangling_symlinks) {
				continue;
			} else if (sp_fs_is_dir(srcname)) {
				rc = copytree_rec(srcname, dstname, opts, errors);
			} else {
				rc = sp_fs_copy2(srcname, dstname) ? 0 : -1;
			}
		} else if (e->is_dir) {
			rc = copytree_rec(srcname, dstname, opts, errors);
		} else {
			rc = sp_fs_copy2(srcname, dstname) ? 0 : -1;
		}

		if (rc < 0) {
			if (sp_err_is(&ShutilError) && spv_is_list(sp_err_payload())) {
				spv_extend(errors, sp_err_payload());
			} else if (sp_err_is(&OSError)) {
				copy_error(errors, srcname, dstname, sp_err_msg());
			} else {
				return -1;
			}

			sp_err_clear();
		}
	}

	if (copy_stat(src, dst, true) < 0) {
		if (!sp_err_is(&OSError))
			return -1;

		copy_error(errors, src, dst, sp_err_msg());
		sp_err_clear();
	}

	return 0;
}

char *sp_fs_copytree(const char *src, const char *dst, const struct sp_copytree_opts *opts)
{
	struct sp_copytree_opts dflt = { 0 };
	sp_val *errors = spv_list();

	if (!opts)
		opts = &dflt;

	if (copytree_rec(nn(src), nn(dst), opts, errors) < 0)
		return NULL;

	if (spv_len(errors))
		return sp_raise_with(&ShutilError, errors, "%s", copy_errors_text(errors));

	return sp_strdup(nn(dst));
}

/**
 * @brief Last component of a path, trailing slashes ignored.
 *
 * @param path  Path.
 * @return The component.
 */

static char *base_name(const char *path)
{
	return sp_path_basename(sp_rstrip_chars(path, "/"));
}

/**
 * @brief Whether dst lies inside the directory src.
 *
 * @param src  Directory.
 * @param dst  Candidate path.
 * @return true when the absolute dst starts with the absolute src.
 */

static bool dest_in_src(const char *src, const char *dst)
{
	char *s = sp_path_abspath(src), *d = sp_path_abspath(dst);

	if (!s || !d) {
		sp_err_clear();

		return false;
	}

	if (!sp_endswith(s, "/"))
		s = sp_cat(s, "/", NULL);

	if (!sp_endswith(d, "/"))
		d = sp_cat(d, "/", NULL);

	return sp_startswith(d, s);
}

char *sp_fs_move(const char *src, const char *dst)
{
	char *real_dst = sp_strdup(nn(dst));
	struct sp_copytree_opts opts = { .symlinks = true };

	src = nn(src);

	if (sp_fs_is_dir(dst)) {
		bool same = sp_fs_samefile(src, dst);

		sp_err_clear();

		if (same && !sp_fs_is_link(src)) {
			if (sp_fs_rename(src, dst) < 0)
				return NULL;

			return real_dst;
		}

		real_dst = sp_path_join(dst, base_name(src), NULL);

		if (sp_fs_exists(real_dst))
			return sp_raise(&ShutilError, "Destination path '%s' already exists", real_dst);
	}

	if (rename(src, real_dst) == 0)
		return real_dst;

	if (sp_fs_is_link(src)) {
		char *linkto = sp_fs_readlink(src);

		if (!linkto || sp_fs_symlink(linkto, real_dst) < 0 || sp_fs_remove(src) < 0)
			return NULL;
	} else if (sp_fs_is_dir(src)) {
		if (dest_in_src(src, dst))
			return sp_raise(&ShutilError, "Cannot move a directory '%s' into itself '%s'.",
					src, dst);

		if (!sp_fs_copytree(src, real_dst, &opts) || sp_fs_rmtree(src, false) < 0)
			return NULL;
	} else {
		if (!sp_fs_copy2(src, real_dst) || sp_fs_remove(src) < 0)
			return NULL;
	}

	return real_dst;
}

int sp_fs_symlink(const char *target, const char *link)
{
	if (symlink(nn(target), nn(link)) < 0)
		return raise_errno2(errno, nn(target), nn(link));

	return 0;
}

char *sp_fs_readlink(const char *path)
{
	char *target = read_link(nn(path));

	if (!target)
		return sp_raise_errno(errno, nn(path));

	return target;
}

int sp_fs_disk_usage(const char *path, struct sp_disk_usage *out)
{
	struct statvfs st;

	if (statvfs(nn(path), &st) < 0)
		return fail(errno, nn(path));

	out->total = (int64_t)st.f_blocks * (int64_t)st.f_frsize;
	out->free = (int64_t)st.f_bavail * (int64_t)st.f_frsize;
	out->used = ((int64_t)st.f_blocks - (int64_t)st.f_bfree) * (int64_t)st.f_frsize;

	return 0;
}

/**
 * @brief Whether a path is an existing, executable non-directory.
 *
 * @param path  Candidate.
 * @return true when it can be run.
 */

static bool is_runnable(const char *path)
{
	return sp_fs_exists(path) && access(path, F_OK | X_OK) == 0 && !sp_fs_is_dir(path);
}

char *sp_fs_which(const char *cmd, const char *path)
{
	struct sp_strv *dirs;
	struct sp_set *seen = sp_set_new();
	size_t i;

	cmd = nn(cmd);

	if (*sp_path_dirname(cmd))
		return is_runnable(cmd) ? sp_strdup(cmd) : NULL;

	if (!path) {
		path = getenv("PATH");

		if (!path) {
			size_t n = confstr(_CS_PATH, NULL, 0);
			char *cs = sp_alloc_atomic(n + 1);

			path = (n && confstr(_CS_PATH, cs, n)) ? cs : "/bin:/usr/bin";
		}
	}

	if (!*path)
		return NULL;

	dirs = sp_split(path, ":");

	for (i = 0; i < dirs->len; i++) {
		char *name;

		if (!sp_set_add(seen, dirs->items[i]))
			continue;

		name = sp_path_join(dirs->items[i], cmd, NULL);

		if (is_runnable(name))
			return name;
	}

	return NULL;
}

bool sp_glob_has_magic(const char *text)
{
	return strpbrk(nn(text), "*?[") != NULL;
}

char *sp_glob_escape(const char *path)
{
	struct sp_buf *buf = sp_buf_new();
	const char *p;

	for (p = nn(path); *p; p++) {
		if (*p == '*' || *p == '?' || *p == '[')
			sp_buf_addf(buf, "[%c]", *p);
		else
			sp_buf_addc(buf, *p);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Joins a directory and a name, either of which may be empty.
 *
 * @param dirname   Directory, or "".
 * @param basename  Name, or "".
 * @return The non-empty one when the other is empty, else their join.
 */

static char *glob_join(const char *dirname, const char *basename)
{
	if (!*dirname || !*basename)
		return sp_strdup(*dirname ? dirname : basename);

	return sp_path_join(dirname, basename, NULL);
}

/**
 * @brief Names in a directory, only those of directories when dironly.
 *
 * @param dirname  Directory; "" is the current one.
 * @param dironly  Keep only directories, links to directories included.
 * @return The names; empty when the directory cannot be listed.
 */

static struct sp_strv *glob_listdir(const char *dirname, bool dironly)
{
	struct sp_vec *entries = sp_fs_scandir(*dirname ? dirname : ".");
	struct sp_strv *names = sp_strv_new();
	size_t i;

	if (!entries) {
		sp_err_clear();

		return names;
	}

	for (i = 0; i < entries->len; i++) {
		struct sp_dirent *e = entries->items[i];

		if (!dironly || sp_dirent_is_dir(e, true))
			sp_strv_push(names, e->name);
	}

	return names;
}

/**
 * @brief Matches a pattern without "/" against the names of a directory.
 *
 * @param dirname  Directory.
 * @param pattern  Pattern of the name.
 * @param dironly  Keep only directories.
 * @param out      Receives the matching names.
 */

static void glob1(const char *dirname, const char *pattern, bool dironly, struct sp_strv *out)
{
	struct sp_strv *names = glob_listdir(dirname, dironly), *visible = sp_strv_new();
	size_t i;

	for (i = 0; i < names->len; i++)
		if (pattern[0] == '.' || names->items[i][0] != '.')
			sp_strv_push(visible, names->items[i]);

	sp_strv_extend(out, sp_fnmatch_filter(visible, pattern));
}

/**
 * @brief Lists a tree below a directory, visible names only, parents first.
 *
 * @param dirname  Directory.
 * @param dironly  Keep only directories.
 * @param out      Receives the paths relative to dirname.
 * @return 0, or -1 with a pending error.
 */

static int rlistdir(const char *dirname, bool dironly, struct sp_strv *out)
{
	struct sp_strv *names = glob_listdir(dirname, dironly), *sub;
	size_t i, k;

	if (sp_check_interrupt() < 0)
		return -1;

	for (i = 0; i < names->len; i++) {
		const char *x = names->items[i];

		if (x[0] == '.')
			continue;

		sp_strv_push(out, x);
		sub = sp_strv_new();

		if (rlistdir(*dirname ? sp_path_join(dirname, x, NULL) : x, dironly, sub) < 0)
			return -1;

		for (k = 0; k < sub->len; k++)
			sp_strv_push(out, glob_join(x, sub->items[k]));
	}

	return 0;
}

/**
 * @brief "**" below a directory: the directory itself as "", then every path below.
 *
 * @param dirname  Directory.
 * @param dironly  Keep only directories.
 * @param out      Receives the paths relative to dirname.
 * @return 0, or -1 with a pending error.
 */

static int glob2(const char *dirname, bool dironly, struct sp_strv *out)
{
	if (!*dirname || sp_fs_is_dir(dirname))
		sp_strv_push(out, "");

	return rlistdir(dirname, dironly, out);
}

/**
 * @brief A literal name in a directory: itself when it exists.
 *
 * @param dirname   Directory.
 * @param basename  Name; "" asks whether dirname is a directory.
 * @param out       Receives the name when it exists.
 */

static void glob0(const char *dirname, const char *basename, struct sp_strv *out)
{
	if (*basename) {
		if (sp_fs_lexists(glob_join(dirname, basename)))
			sp_strv_push(out, basename);
	} else if (sp_fs_is_dir(dirname)) {
		sp_strv_push(out, basename);
	}
}

/**
 * @brief Expands a pattern, appending the matches to out.
 *
 * @param pathname   Pattern.
 * @param recursive  "**" is recursive.
 * @param dironly    Keep only directories.
 * @param out        Receives the matches.
 * @return 0, or -1 with a pending error.
 */

static int iglob(const char *pathname, bool recursive, bool dironly, struct sp_strv *out)
{
	struct sp_strv *dirs, *names;
	char *dirname, *basename;
	size_t i, k;

	sp_path_split(pathname, &dirname, &basename);

	if (!sp_glob_has_magic(pathname)) {
		if (*basename) {
			if (sp_fs_lexists(pathname))
				sp_strv_push(out, pathname);
		} else if (sp_fs_is_dir(dirname)) {
			sp_strv_push(out, pathname);
		}

		return 0;
	}

	if (!*dirname) {
		if (recursive && sp_streq(basename, "**"))
			return glob2("", dironly, out);

		glob1("", basename, dironly, out);

		return 0;
	}

	dirs = sp_strv_new();

	if (!sp_streq(dirname, pathname) && sp_glob_has_magic(dirname)) {
		if (iglob(dirname, recursive, true, dirs) < 0)
			return -1;
	} else {
		sp_strv_push(dirs, dirname);
	}

	for (i = 0; i < dirs->len; i++) {
		names = sp_strv_new();

		if (!sp_glob_has_magic(basename)) {
			glob0(dirs->items[i], basename, names);
		} else if (recursive && sp_streq(basename, "**")) {
			if (glob2(dirs->items[i], dironly, names) < 0)
				return -1;
		} else {
			glob1(dirs->items[i], basename, dironly, names);
		}

		for (k = 0; k < names->len; k++)
			sp_strv_push(out, sp_path_join(dirs->items[i], names->items[k], NULL));
	}

	return 0;
}

struct sp_strv *sp_glob(const char *pattern, bool recursive)
{
	struct sp_strv *out = sp_strv_new();

	pattern = nn(pattern);

	if (iglob(pattern, recursive, false, out) < 0)
		return NULL;

	/* The leading "" that stands for the start directory itself is dropped. */

	if ((!*pattern || (recursive && sp_startswith(pattern, "**"))) && out->len &&
	    !*out->items[0])
		sp_strv_pop(out, 0);

	return out;
}

/**
 * @brief Applies the pattern components from idx on to one directory.
 *
 * @param parent  Directory reached so far, in the form of sp_path_pure().
 * @param parts   Pattern components; "" at the end asks for directories.
 * @param idx     First component still to apply.
 * @param out     Receives the matching paths.
 * @param seen    Paths already given, for patterns with two "**"; may be NULL.
 * @return 0, or -1 with a pending error.
 */

static int select_parts(const char *parent, const struct sp_strv *parts, size_t idx,
			struct sp_strv *out, struct sp_set *seen)
{
	const char *pat;
	size_t i, k;

	if (idx >= parts->len || !*parts->items[idx]) {
		if (!seen || sp_set_add(seen, parent))
			sp_strv_push(out, parent);

		return 0;
	}

	if (sp_check_interrupt() < 0)
		return -1;

	pat = parts->items[idx];

	if (sp_streq(pat, "**")) {
		struct sp_strv *stack = sp_strv_of(parent, NULL);
		struct sp_set *dedup = seen;

		for (k = idx; k < parts->len && sp_streq(parts->items[k], "**"); k++)
			;

		for (i = k; i < parts->len; i++)
			if (sp_streq(parts->items[i], "**") && !dedup)
				dedup = sp_set_new();

		if (select_parts(parent, parts, k, out, dedup) < 0)
			return -1;

		/* Each directory's sub-directories are tried together, before their own. */

		while (stack->len) {
			const char *dir = sp_strv_pop(stack, -1);
			struct sp_vec *entries = sp_fs_scandir(dir);
			struct sp_strv *subdirs = sp_strv_new();

			if (!entries) {
				sp_err_clear();
				continue;
			}

			for (i = 0; i < entries->len; i++) {
				struct sp_dirent *e = entries->items[i];

				if (e->is_dir)
					sp_strv_push(subdirs, child_path(dir, e->name));
			}

			for (i = 0; i < subdirs->len; i++)
				if (select_parts(subdirs->items[i], parts, k, out, dedup) < 0)
					return -1;

			for (i = subdirs->len; i > 0; i--)
				sp_strv_push(stack, subdirs->items[i - 1]);
		}

		return 0;
	}

	if (sp_streq(pat, ".."))
		return select_parts(child_path(parent, ".."), parts, idx + 1, out, seen);

	{
		struct sp_vec *entries = sp_fs_scandir(parent);
		bool dironly = idx + 1 < parts->len;

		if (!entries) {
			sp_err_clear();

			return 0;
		}

		for (i = 0; i < entries->len; i++) {
			struct sp_dirent *e = entries->items[i];

			if (dironly && !sp_dirent_is_dir(e, true))
				continue;

			if (sp_fnmatchcase(e->name, pat) &&
			    select_parts(child_path(parent, e->name), parts, idx + 1, out, seen) < 0)
				return -1;
		}
	}

	return 0;
}

/**
 * @brief Splits and checks the pattern of a path object glob.
 *
 * @param pattern  Relative pattern.
 * @param prefix   Components put in front ("**" for a recursive glob), or NULL.
 * @return The components; NULL with a pending error.
 */

static struct sp_strv *glob_parts(const char *pattern, const char *prefix)
{
	struct pure p = pure_parse(pattern);
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	if (*p.root)
		return sp_raise(&NotImplementedError, "Non-relative patterns are unsupported");

	if (prefix)
		sp_strv_push(parts, prefix);

	sp_strv_extend(parts, p.tail);

	if (sp_endswith(pattern, "/"))
		sp_strv_push(parts, "");

	for (i = 0; i < parts->len; i++)
		if (!sp_streq(parts->items[i], "**") && strstr(parts->items[i], "**"))
			return sp_raise(&ValueError,
					"Invalid pattern: '**' can only be an entire path component");

	return parts;
}

/**
 * @brief Runs a path object glob from its components.
 *
 * @param dir    Directory to search.
 * @param parts  Pattern components.
 * @return The matching paths; NULL with a pending error.
 */

static struct sp_strv *glob_run(const char *dir, const struct sp_strv *parts)
{
	struct sp_strv *out = sp_strv_new();

	if (!sp_fs_is_dir(dir))
		return out;

	if (select_parts(sp_path_pure(dir), parts, 0, out, NULL) < 0)
		return NULL;

	return out;
}

struct sp_strv *sp_fs_glob(const char *dir, const char *pattern)
{
	struct sp_strv *parts;

	if (!pattern || !*pattern)
		return sp_raise(&ValueError, "Unacceptable pattern: ''");

	parts = glob_parts(pattern, NULL);

	if (!parts)
		return NULL;

	return glob_run(dir, parts);
}

struct sp_strv *sp_fs_rglob(const char *dir, const char *pattern)
{
	struct sp_strv *parts = glob_parts(nn(pattern), "**");

	if (!parts)
		return NULL;

	return glob_run(dir, parts);
}

/**
 * @brief Eight random characters for a temporary name.
 *
 * @return The characters, from the lowercase letters, digits and "_".
 */

static char *random_name(void)
{
	static const char chars[] = "abcdefghijklmnopqrstuvwxyz0123456789_";
	unsigned char bytes[8];
	char *out = sp_alloc_atomic(9);
	size_t i;

	if (getrandom(bytes, sizeof(bytes), 0) != (ssize_t)sizeof(bytes)) {
		struct timespec ts;

		clock_gettime(CLOCK_REALTIME, &ts);
		srandom((unsigned)(ts.tv_nsec ^ getpid()));

		for (i = 0; i < sizeof(bytes); i++)
			bytes[i] = (unsigned char)random();
	}

	for (i = 0; i < 8; i++)
		out[i] = chars[bytes[i] % (sizeof(chars) - 1)];

	return out;
}

/**
 * @brief Whether a file can be created and written in a directory.
 *
 * @param dir  Candidate directory.
 * @return true when a test file could be written and removed.
 */

static bool dir_usable(const char *dir)
{
	int attempt;

	for (attempt = 0; attempt < 100; attempt++) {
		char *name = sp_path_join(dir, random_name(), NULL);
		int fd = open(name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		bool ok;

		if (fd < 0) {
			if (errno == EEXIST)
				continue;

			return false;
		}

		ok = write(fd, "blat", 4) == 4;
		close(fd);
		unlink(name);

		return ok;
	}

	return false;
}

char *sp_fs_gettempdir(void)
{
	static char *cached;
	static const char *const envs[] = { "TMPDIR", "TEMP", "TMP" };
	struct sp_strv *dirs;
	struct sp_buf *msg;
	char *cwd;
	size_t i;

	if (cached)
		return sp_strdup(cached);

	dirs = sp_strv_new();

	for (i = 0; i < SP_ARRAY_LEN(envs); i++)
		if (getenv(envs[i]))
			sp_strv_push(dirs, getenv(envs[i]));

	sp_strv_push(dirs, "/tmp");
	sp_strv_push(dirs, "/var/tmp");
	sp_strv_push(dirs, "/usr/tmp");
	cwd = getcwd(NULL, 0);
	sp_strv_push(dirs, cwd ? sp_strdup(cwd) : ".");
	free(cwd);

	for (i = 0; i < dirs->len; i++) {
		char *dir = (char *)dirs->items[i];

		if (!sp_streq(dir, ".")) {
			dir = sp_path_abspath(dir);

			if (!dir) {
				sp_err_clear();
				continue;
			}
		}

		if (dir_usable(dir)) {
			cached = sp_strdup(dir);

			return sp_strdup(cached);
		}
	}

	msg = sp_buf_new();

	for (i = 0; i < dirs->len; i++)
		sp_buf_addf(msg, "%s%s", i ? ", " : "", sp_repr(dirs->items[i]));

	return sp_raise_with(&FileNotFoundError, spv_dict_of("errno", spv_int(ENOENT), NULL),
			     "[Errno %d] No usable temporary directory found in [%s]", ENOENT,
			     sp_buf_str(msg));
}

/**
 * @brief Directory where a temporary entry is created.
 *
 * @param dir  Requested directory, or NULL.
 * @return dir, or sp_fs_gettempdir(); NULL with a pending error.
 */

static const char *temp_dir(const char *dir)
{
	return dir ? dir : sp_fs_gettempdir();
}

char *sp_fs_mkdtemp(const char *prefix, const char *suffix, const char *dir)
{
	int attempt;

	dir = temp_dir(dir);

	if (!dir)
		return NULL;

	for (attempt = 0; attempt < 10000; attempt++) {
		char *name = sp_path_join(dir, sp_cat(prefix ? prefix : "tmp", random_name(),
						      nn(suffix), NULL), NULL);

		if (mkdir(name, 0700) == 0)
			return sp_path_abspath(name);

		if (errno != EEXIST)
			return sp_raise_errno(errno, name);
	}

	return sp_raise_errno(EEXIST, "No usable temporary directory name found");
}

int sp_fs_mkstemp(const char *prefix, const char *suffix, const char *dir, char **path)
{
	int attempt;

	dir = temp_dir(dir);

	if (!dir)
		return -1;

	for (attempt = 0; attempt < 10000; attempt++) {
		char *name = sp_path_join(dir, sp_cat(prefix ? prefix : "tmp", random_name(),
						      nn(suffix), NULL), NULL);
		int fd = open(name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);

		if (fd >= 0) {
			*path = sp_path_abspath(name);

			if (!*path) {
				close(fd);

				return -1;
			}

			return fd;
		}

		if (errno != EEXIST)
			return fail(errno, name);
	}

	return fail(EEXIST, "No usable temporary file name found");
}

FILE *sp_fs_named_tempfile(const char *prefix, const char *suffix, const char *dir, char **path)
{
	int fd = sp_fs_mkstemp(prefix, suffix, dir, path);
	FILE *stream;

	if (fd < 0)
		return NULL;

	stream = sp_fd_fdopen(fd, "w+");

	if (!stream)
		close(fd);

	return stream;
}

const char *sp_env_get(const char *name, const char *dflt)
{
	const char *value = getenv(nn(name));

	return value ? sp_strdup(value) : dflt;
}

bool sp_env_has(const char *name)
{
	return getenv(nn(name)) != NULL;
}

int sp_env_set(const char *name, const char *value)
{
	name = nn(name);

	if (!*name || strchr(name, '='))
		return SP_RAISE_INT(&ValueError, "illegal environment variable name");

	if (setenv(name, nn(value), 1) < 0)
		return fail(errno, NULL);

	return 0;
}

const char *sp_env_setdefault(const char *name, const char *value)
{
	if (sp_env_has(name))
		return sp_env_get(name, NULL);

	if (sp_env_set(name, value) < 0)
		return NULL;

	return sp_strdup(nn(value));
}

bool sp_env_unset(const char *name)
{
	bool had = sp_env_has(name);

	if (had)
		unsetenv(nn(name));

	return had;
}

sp_val *sp_environ(void)
{
	sp_val *env = spv_dict();
	char **e;

	for (e = environ; e && *e; e++) {
		const char *eq = strchr(*e, '=');

		/* An entry without "=" or with an empty name is not a variable. */

		if (!eq || eq == *e)
			continue;

		spv_set_str(env, sp_strndup(*e, (size_t)(eq - *e)), eq + 1);
	}

	return env;
}

struct sp_strv *sp_env_to_envp(const sp_val *env)
{
	struct sp_strv *out = sp_strv_new();
	const char *k;
	sp_val *v;

	if (!env)
		return out;

	SPV_DICT_FOREACH(env, k, v) {
		sp_strv_push(out, sp_cat(k, "=", spv_is_str(v) ? spv_as_str(v) : spv_to_str(v),
					 NULL));
	}

	return out;
}

int sp_fs_chdir(const char *path)
{
	if (chdir(nn(path)) < 0)
		return fail(errno, nn(path));

	return 0;
}

int64_t sp_os_getpid(void)
{
	return (int64_t)getpid();
}

int64_t sp_os_getppid(void)
{
	return (int64_t)getppid();
}

int64_t sp_os_getuid(void)
{
	return (int64_t)getuid();
}

char *sp_os_username(void)
{
	static const char *const names[] = { "LOGNAME", "USER", "LNAME", "USERNAME" };
	struct passwd pw, *found = NULL;
	char buf[16384];
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		const char *user = getenv(names[i]);

		if (user && *user)
			return sp_strdup(user);
	}

	if (getpwuid_r(getuid(), &pw, buf, sizeof(buf), &found) != 0 || !found)
		return sp_raise(&KeyError, "'getpwuid(): uid not found: %lld'", (long long)getuid());

	return sp_strdup(found->pw_name);
}

char *sp_os_hostname(void)
{
	struct utsname u;

	if (uname(&u) < 0)
		return sp_strdup("");

	return sp_strdup(u.nodename);
}

int64_t sp_os_cpu_count(void)
{
	long n = sysconf(_SC_NPROCESSORS_ONLN);

	return n > 0 ? (int64_t)n : 0;
}

char *sp_os_system(void)
{
	struct utsname u;

	if (uname(&u) < 0)
		return sp_strdup("");

	return sp_strdup(u.sysname);
}

char *sp_os_release(void)
{
	struct utsname u;

	if (uname(&u) < 0)
		return sp_strdup("");

	return sp_strdup(u.release);
}

char *sp_os_machine(void)
{
	struct utsname u;

	if (uname(&u) < 0)
		return sp_strdup("");

	return sp_strdup(u.machine);
}

char *sp_os_platform(void)
{
	return sp_fmt("%s-%s-%s-with-glibc%s", sp_os_system(), sp_os_release(), sp_os_machine(),
		      gnu_get_libc_version());
}
