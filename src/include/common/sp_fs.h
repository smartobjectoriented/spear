/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Files, paths and the process environment.
 *
 * A path is a plain string. The sp_path_ functions only look at the text
 * (unless stated otherwise), the sp_fs_ functions touch the file system, the
 * sp_fd_ functions work on a descriptor and the sp_file_ functions on a
 * stream. sp_env_ and sp_os_ describe the process.
 *
 * A failing system call raises the OSError subclass of its errno through
 * sp_raise_errno(), with the path in the message, and the function returns
 * its sentinel: NULL for a pointer, -1 for an int, false for a bool. A
 * NULL string argument reads as "".
 */

#ifndef SP_FS_H
#define SP_FS_H

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <common/sp_coll.h>
#include <common/sp_core.h>
#include <common/sp_str.h>
#include <common/sp_val.h>

/* Raised by the tree copy with the list of what could not be copied. */

SP_EXC_DECLARE(ShutilError);
SP_EXC_DECLARE(SameFileError);

/**
 * @brief Joins path components with "/".
 *
 * A component that starts with "/" discards everything before it; an empty
 * last component leaves a trailing "/".
 *
 * @param first  First component, followed by the others and a final NULL.
 * @return The joined path.
 */

char *sp_path_join(const char *first, ...) __attribute__((sentinel));

/**
 * @brief Joins the components of a list, as sp_path_join().
 *
 * @param parts  Components; an empty list gives "".
 * @return The joined path.
 */

char *sp_path_joinv(const struct sp_strv *parts);

/**
 * @brief Directory part of a path: everything before the last "/".
 *
 * Trailing slashes are removed from the result unless it is only slashes;
 * "a/b/" gives "a/b" and "name" gives "".
 *
 * @param path  Path to split.
 * @return The head.
 */

char *sp_path_dirname(const char *path);

/**
 * @brief Last component of a path: everything after the last "/".
 *
 * "a/b/" gives "".
 *
 * @param path  Path to split.
 * @return The tail.
 */

char *sp_path_basename(const char *path);

/**
 * @brief Splits a path into sp_path_dirname() and sp_path_basename().
 *
 * @param path  Path to split.
 * @param head  Receives the directory part; may be NULL.
 * @param tail  Receives the last component; may be NULL.
 */

void sp_path_split(const char *path, char **head, char **tail);

/**
 * @brief Splits off the extension: the last dot of the last component on.
 *
 * Leading dots of the last component are not an extension: ".bashrc" has
 * none and "..x.c" has ".c".
 *
 * @param path  Path to split.
 * @param root  Receives the path without its extension; may be NULL.
 * @param ext   Receives the extension, dot included, or ""; may be NULL.
 */

void sp_path_splitext(const char *path, char **root, char **ext);

/**
 * @brief Collapses "//", "." and ".." in the text of a path.
 *
 * Exactly two leading slashes are kept; "" gives ".". Symbolic links are
 * not looked at.
 *
 * @param path  Path to normalise.
 * @return The normalised path.
 */

char *sp_path_normpath(const char *path);

/**
 * @brief Absolute, normalised form of a path, relative to the current directory.
 *
 * @param path  Path to make absolute.
 * @return The absolute path; NULL with a pending error.
 * @exception FileNotFoundError when the current directory no longer exists.
 */

char *sp_path_abspath(const char *path);

/**
 * @brief Canonical path: symbolic links resolved as far as the path exists.
 *
 * Components that do not exist are kept as written, and a link loop leaves
 * the looping part unresolved.
 *
 * @param path  Path to resolve.
 * @return The canonical absolute path; NULL with a pending error.
 * @exception OSError when the current directory or a link cannot be read.
 */

char *sp_path_realpath(const char *path);

/**
 * @brief Canonical path, as the resolve method of a path object.
 *
 * Same result as sp_path_realpath() when not strict, except that a link
 * loop is an error.
 *
 * @param path    Path to resolve.
 * @param strict  Every component must exist.
 * @return The canonical absolute path; NULL with a pending error.
 * @exception FileNotFoundError when strict and a component is missing.
 * @exception RuntimeError "Symlink loop from '...'" on a link loop.
 */

char *sp_path_resolve(const char *path, bool strict);

/**
 * @brief Relative path that leads from start to path.
 *
 * Both are made absolute first; the same location gives ".".
 *
 * @param path   Destination.
 * @param start  Origin; NULL is the current directory.
 * @return The relative path; NULL with a pending error.
 * @exception ValueError "no path specified" when path is empty.
 */

char *sp_path_relpath(const char *path, const char *start);

/**
 * @brief Longest path that is a parent of every given path, by whole components.
 *
 * @param paths  Paths to compare.
 * @return The common path, without trailing slash; NULL with a pending error.
 * @exception ValueError "commonpath() arg is an empty sequence", or
 *            "Can't mix absolute and relative paths".
 */

char *sp_path_commonpath(const struct sp_strv *paths);

/**
 * @brief Longest common leading text of the strings, character by character.
 *
 * @param items  Strings to compare.
 * @return The common prefix; "" for an empty list.
 */

char *sp_path_commonprefix(const struct sp_strv *items);

/**
 * @brief Whether the path starts with "/".
 *
 * @param path  Path to test.
 * @return true for an absolute path.
 */

bool sp_path_isabs(const char *path);

/**
 * @brief Replaces a leading "~" or "~user" by that home directory.
 *
 * "~" reads $HOME, then the password database. The path is returned
 * unchanged when the home directory is unknown.
 *
 * @param path  Path to expand.
 * @return The expanded path.
 */

char *sp_path_expanduser(const char *path);

/**
 * @brief Replaces "$NAME" and "${NAME}" by environment values.
 *
 * A reference to an unset variable is left as written; substituted values
 * are not expanded again.
 *
 * @param path  Text to expand.
 * @return The expanded text.
 */

char *sp_path_expandvars(const char *path);

/**
 * @brief Text of a path object built from this string.
 *
 * Repeated slashes, "." components and the trailing slash go; ".." stays;
 * exactly two leading slashes are kept; "" gives ".".
 *
 * @param path  Path as written.
 * @return The normal textual form.
 */

char *sp_path_pure(const char *path);

/**
 * @brief Path object division: base / a / b, in the form of sp_path_pure().
 *
 * @param base  Left operand, followed by the right operands and a final NULL.
 * @return The joined path in normal form.
 */

char *sp_path_div(const char *base, ...) __attribute__((sentinel));

/**
 * @brief Logical parent of a path object: the path without its last component.
 *
 * "a" gives ".", "/" gives "/" and "." gives ".". The path is taken in the
 * form of sp_path_pure(), as for every function down to sp_path_as_uri().
 *
 * @param path  Path.
 * @return The parent.
 */

char *sp_path_parent(const char *path);

/**
 * @brief Every logical ancestor of a path, nearest first.
 *
 * "/a/b" gives "/a", "/"; "a/b" gives "a", ".".
 *
 * @param path  Path.
 * @return The ancestors; empty for a path without components.
 */

struct sp_strv *sp_path_parents(const char *path);

/**
 * @brief Last component of a path object; "" for "/" and ".".
 *
 * @param path  Path.
 * @return The name.
 */

char *sp_path_name(const char *path);

/**
 * @brief Name without its last suffix.
 *
 * @param path  Path.
 * @return The stem; ".bashrc" and "a." are their own stem.
 */

char *sp_path_stem(const char *path);

/**
 * @brief Last suffix of the name, dot included.
 *
 * A leading or a trailing dot does not start a suffix.
 *
 * @param path  Path.
 * @return The suffix, or "".
 */

char *sp_path_suffix(const char *path);

/**
 * @brief Every suffix of the name: "a.tar.gz" gives ".tar", ".gz".
 *
 * @param path  Path.
 * @return The suffixes, dots included.
 */

struct sp_strv *sp_path_suffixes(const char *path);

/**
 * @brief Components of a path object, the root first when there is one.
 *
 * @param path  Path.
 * @return "/a/b" gives "/", "a", "b"; "." gives an empty list.
 */

struct sp_strv *sp_path_parts(const char *path);

/**
 * @brief Path with its last component replaced.
 *
 * @param path  Path.
 * @param name  New last component.
 * @return The new path; NULL with a pending error.
 * @exception ValueError when the path has no name ("PosixPath('.') has an
 *            empty name") or the new name is empty, "." or holds a "/"
 *            ("Invalid name '...'").
 */

char *sp_path_with_name(const char *path, const char *name);

/**
 * @brief Path with the stem of its name replaced, the suffix kept.
 *
 * @param path  Path.
 * @param stem  New stem.
 * @return The new path; NULL with a pending error.
 * @exception ValueError as sp_path_with_name().
 */

char *sp_path_with_stem(const char *path, const char *stem);

/**
 * @brief Path with its suffix replaced, added, or removed when suffix is "".
 *
 * @param path    Path.
 * @param suffix  New suffix, with its leading dot.
 * @return The new path; NULL with a pending error.
 * @exception ValueError "Invalid suffix '...'" or "... has an empty name".
 */

char *sp_path_with_suffix(const char *path, const char *suffix);

/**
 * @brief Path relative to an ancestor, compared by whole components.
 *
 * @param path   Path.
 * @param other  Ancestor.
 * @return The remaining components, "." when both are equal; NULL with a
 *         pending error.
 * @exception ValueError "'/a/b' is not in the subpath of '/c'".
 */

char *sp_path_relative_to(const char *path, const char *other);

/**
 * @brief Whether other is the path itself or one of its logical ancestors.
 *
 * @param path   Path.
 * @param other  Candidate ancestor.
 * @return true when sp_path_relative_to() would succeed.
 */

bool sp_path_is_relative_to(const char *path, const char *other);

/**
 * @brief Matches a path against a glob pattern, from the right.
 *
 * A relative pattern must match the last components of the path, an
 * absolute one the whole path. "*" and "?" stay inside one component.
 *
 * @param path     Path.
 * @param pattern  Glob pattern.
 * @return true on a match; false with a pending error for an empty pattern.
 * @exception ValueError "empty pattern".
 */

bool sp_path_match(const char *path, const char *pattern);

/**
 * @brief "file://" URI of an absolute path, percent-encoded.
 *
 * @param path  Absolute path.
 * @return The URI; NULL with a pending error.
 * @exception ValueError "relative path can't be expressed as a file URI".
 */

char *sp_path_as_uri(const char *path);

/**
 * @brief Home directory of the current user: the expansion of "~".
 *
 * @return The home directory, "~" when it cannot be determined.
 */

char *sp_path_home(void);

/**
 * @brief Orders two paths as path objects do: component by component.
 *
 * This differs from comparing the strings when a name holds a character
 * below "/", such as "-" or ".".
 *
 * @param a  First path.
 * @param b  Second path.
 * @return Negative, zero or positive.
 */

int sp_path_cmp(const char *a, const char *b);

/**
 * @brief Sorts paths in the order of sp_path_cmp(): sorted() of path objects.
 *
 * @param paths  List sorted in place, stably.
 */

void sp_path_sort(struct sp_strv *paths);

/**
 * @brief Whether the path exists, following symbolic links.
 *
 * @param path  Path to test.
 * @return false as well when it cannot be examined.
 */

bool sp_fs_exists(const char *path);

/**
 * @brief Whether the path exists, a dangling symbolic link included.
 *
 * @param path  Path to test.
 * @return true when the entry exists.
 */

bool sp_fs_lexists(const char *path);

/**
 * @brief Whether the path is a regular file, following symbolic links.
 *
 * @param path  Path to test.
 * @return true for a regular file.
 */

bool sp_fs_is_file(const char *path);

/**
 * @brief Whether the path is a directory, following symbolic links.
 *
 * @param path  Path to test.
 * @return true for a directory.
 */

bool sp_fs_is_dir(const char *path);

/**
 * @brief Whether the path itself is a symbolic link.
 *
 * @param path  Path to test.
 * @return true for a symbolic link.
 */

bool sp_fs_is_link(const char *path);

/**
 * @brief Whether two paths name the same file (same device and inode).
 *
 * @param a  First path.
 * @param b  Second path.
 * @return The answer; false with a pending error when one cannot be examined
 *         (test sp_err()).
 * @exception OSError from stat().
 */

bool sp_fs_samefile(const char *a, const char *b);

/**
 * @brief Tests the access rights of the real user on a path.
 *
 * @param path  Path to test.
 * @param mode  F_OK, or a combination of R_OK, W_OK and X_OK.
 * @return true when access is granted; never raises.
 */

bool sp_fs_access(const char *path, int mode);

/**
 * @brief What stat() reports about a file.
 *
 * The st_mode predicates are those of <sys/stat.h>: S_ISDIR(st.mode), ...
 */

struct sp_stat {
	int64_t size;
	double mtime;		/**< Seconds, with the precision of a double. */
	double atime;
	double ctime;
	int64_t mtime_ns;
	int64_t atime_ns;
	int64_t ctime_ns;
	uint32_t mode;		/**< File type and permission bits. */
	uint32_t uid;
	uint32_t gid;
	uint64_t ino;
	uint64_t dev;
	uint64_t nlink;
};

/**
 * @brief Examines a path, following symbolic links.
 *
 * @param path  Path to examine.
 * @param out   Receives the result.
 * @return 0, or -1 with a pending error.
 * @exception OSError (FileNotFoundError, PermissionError, ...) from stat().
 */

int sp_fs_stat(const char *path, struct sp_stat *out);

/**
 * @brief Examines a path without following a final symbolic link.
 *
 * @param path  Path to examine.
 * @param out   Receives the result.
 * @return 0, or -1 with a pending error.
 * @exception OSError from lstat().
 */

int sp_fs_lstat(const char *path, struct sp_stat *out);

/**
 * @brief Size of a file in bytes.
 *
 * @param path  Path to examine.
 * @return The size, or -1 with a pending error.
 * @exception OSError from stat().
 */

int64_t sp_fs_getsize(const char *path);

/**
 * @brief Modification time of a file, in seconds since the epoch.
 *
 * @param path  Path to examine.
 * @return The time; -1 with a pending error on failure (test sp_err()).
 * @exception OSError from stat().
 */

double sp_fs_getmtime(const char *path);

/** How undecodable bytes are treated when a file is read as text. */

enum sp_decode {
	SP_DECODE_STRICT,	/**< Raise UnicodeDecodeError. */
	SP_DECODE_REPLACE,	/**< One U+FFFD per malformed sequence. */
	SP_DECODE_IGNORE,	/**< Drop malformed sequences. */
	SP_DECODE_RAW,		/**< Keep the bytes as they are (surrogateescape). */
};

/**
 * @brief Reads a whole file as UTF-8 text.
 *
 * "\r\n" and "\r" become "\n", as a stream opened in text mode gives them.
 * A NUL byte in the file ends the C string early: use sp_fs_read_bytes()
 * for data that may hold one.
 *
 * @param path  File to read.
 * @return The text; NULL with a pending error.
 * @exception OSError from open() or read() (FileNotFoundError,
 *            IsADirectoryError, PermissionError, ...).
 * @exception UnicodeDecodeError "'utf-8' codec can't decode byte 0xff in
 *            position 0: invalid start byte".
 */

char *sp_fs_read_text(const char *path);

/**
 * @brief Reads a whole file as text with a chosen error policy.
 *
 * With SP_DECODE_REPLACE and SP_DECODE_IGNORE a NUL byte is treated as a
 * malformed sequence, so the whole text stays reachable.
 *
 * @param path          File to read.
 * @param errors        Treatment of malformed UTF-8.
 * @param raw_newlines  Keep "\r" as read (a stream opened with newline="").
 * @return The text; NULL with a pending error.
 * @exception OSError from open() or read().
 * @exception UnicodeDecodeError with SP_DECODE_STRICT.
 */

char *sp_fs_read_text_ex(const char *path, enum sp_decode errors, bool raw_newlines);

/**
 * @brief Reads at most max_chars characters from the start of a text file.
 *
 * Only what is returned is decoded: malformed bytes further in the file do
 * not raise.
 *
 * @param path       File to read.
 * @param max_chars  Limit in code points, after newline translation.
 * @param errors     Treatment of malformed UTF-8.
 * @return The text; NULL with a pending error.
 * @exception OSError from open() or read().
 * @exception UnicodeDecodeError with SP_DECODE_STRICT.
 */

char *sp_fs_read_text_limit(const char *path, int64_t max_chars, enum sp_decode errors);

/**
 * @brief Reads a whole file as bytes.
 *
 * The data is followed by a NUL that is not counted in len.
 *
 * @param path  File to read.
 * @return The content; NULL with a pending error.
 * @exception OSError from open() or read().
 */

struct sp_bytes *sp_fs_read_bytes(const char *path);

/**
 * @brief Reads at most limit bytes from the start of a file.
 *
 * @param path   File to read.
 * @param limit  Maximum number of bytes.
 * @return The content; NULL with a pending error.
 * @exception OSError from open() or read().
 */

struct sp_bytes *sp_fs_read_bytes_limit(const char *path, int64_t limit);

/**
 * @brief Reads a text file as its lines, as iterating over the stream does.
 *
 * Lines end at "\n" only, after newline translation; a last line without
 * newline is returned too.
 *
 * @param path      File to read.
 * @param keepends  Keep the "\n" at the end of each line.
 * @return The lines; NULL with a pending error.
 * @exception OSError from open() or read().
 * @exception UnicodeDecodeError on malformed UTF-8.
 */

struct sp_strv *sp_fs_read_lines(const char *path, bool keepends);

/**
 * @brief Creates or truncates a file and writes text to it.
 *
 * @param path  File to write, created with mode 0666 less the umask.
 * @param text  Content.
 * @return 0, or -1 with a pending error.
 * @exception OSError from open() or write().
 */

int sp_fs_write_text(const char *path, const char *text);

/**
 * @brief Creates or truncates a file and writes bytes to it.
 *
 * @param path  File to write, created with mode 0666 less the umask.
 * @param data  Content.
 * @param len   Number of bytes.
 * @return 0, or -1 with a pending error.
 * @exception OSError from open() or write().
 */

int sp_fs_write_bytes(const char *path, const void *data, size_t len);

/**
 * @brief Appends text to a file, creating it when missing.
 *
 * The file is opened with O_APPEND and the text goes out in one write(), so
 * that lines of concurrent writers do not interleave.
 *
 * @param path  File to extend, created with mode 0666 less the umask.
 * @param text  Text to append.
 * @return 0, or -1 with a pending error.
 * @exception OSError from open() or write().
 */

int sp_fs_append_text(const char *path, const char *text);

/**
 * @brief Opens a file with explicit flags and mode, writes, and closes it.
 *
 * For a file created with restricted permissions:
 * sp_fs_write_file(path, data, len, O_WRONLY | O_CREAT | O_TRUNC, 0600).
 *
 * @param path   File to write.
 * @param data   Content.
 * @param len    Number of bytes.
 * @param flags  open() flags.
 * @param mode   Permission bits of a created file.
 * @return 0, or -1 with a pending error.
 * @exception OSError from open() or write() (FileExistsError with O_EXCL).
 */

int sp_fs_write_file(const char *path, const void *data, size_t len, int flags, int mode);

/** Options of sp_fs_write_atomic(); a NULL pointer or a zeroed struct gives the defaults. */

struct sp_atomic_opts {
	const char *prefix;	/**< Prefix of the temporary name; NULL is ".tmp-". */
	const char *suffix;	/**< Suffix of the temporary name; NULL is "". */
	int mode;		/**< Permission bits of the result; 0 is 0600. */
	bool sync_dir;		/**< Also fsync() the directory after the rename. */
};

/**
 * @brief Replaces a file by new content, all or nothing.
 *
 * Writes a temporary file in the same directory, flushes it to disk, sets
 * its mode and renames it over the destination. The temporary file is
 * removed when a step fails. The directory must exist.
 *
 * @param path  Destination.
 * @param data  Content.
 * @param len   Number of bytes.
 * @param opts  Options, or NULL.
 * @return 0, or -1 with a pending error.
 * @exception OSError from any of the steps.
 */

int sp_fs_write_atomic(const char *path, const void *data, size_t len,
		       const struct sp_atomic_opts *opts);

/**
 * @brief sp_fs_write_atomic() for a string.
 *
 * @param path  Destination.
 * @param text  Content.
 * @param opts  Options, or NULL.
 * @return 0, or -1 with a pending error.
 * @exception OSError from any of the steps.
 */

int sp_fs_write_text_atomic(const char *path, const char *text,
			    const struct sp_atomic_opts *opts);

/**
 * @brief Opens a stream with a mode string: "r", "w", "a", "x", "r+", "a+", ...
 *
 * A "b" or "t" in the mode is accepted and ignored. The descriptor is
 * close-on-exec. Opening a directory fails, for reading too.
 *
 * @param path  File to open.
 * @param mode  Mode string.
 * @return The stream, to close with sp_file_close() or fclose(); NULL with
 *         a pending error.
 * @exception OSError from open() (FileNotFoundError, IsADirectoryError, ...).
 * @exception ValueError "invalid mode: '...'".
 */

FILE *sp_fs_open(const char *path, const char *mode);

/**
 * @brief Changes the permission bits of a path.
 *
 * @param path  Path to change.
 * @param mode  New permission bits.
 * @return 0, or -1 with a pending error.
 * @exception OSError from chmod().
 */

int sp_fs_chmod(const char *path, int mode);

/**
 * @brief Creates an empty file, or updates the times of an existing one.
 *
 * @param path      File to touch.
 * @param mode      Permission bits of a created file (0666 by default).
 * @param exist_ok  When false, an existing file is an error.
 * @return 0, or -1 with a pending error.
 * @exception OSError from open() (FileExistsError when exist_ok is false).
 */

int sp_fs_touch(const char *path, int mode, bool exist_ok);

/**
 * @brief Sets the size of a file.
 *
 * @param path  File to resize.
 * @param size  New size in bytes.
 * @return 0, or -1 with a pending error.
 * @exception OSError from truncate().
 */

int sp_fs_truncate(const char *path, int64_t size);

/**
 * @brief Opens a descriptor, close-on-exec.
 *
 * @param path   Path to open.
 * @param flags  open() flags: O_RDONLY, O_WRONLY | O_CREAT | O_APPEND, ...
 * @param mode   Permission bits of a created file.
 * @return The descriptor, or -1 with a pending error.
 * @exception OSError from open().
 */

int sp_fd_open(const char *path, int flags, int mode);

/**
 * @brief Closes a descriptor.
 *
 * @param fd  Descriptor.
 * @return 0, or -1 with a pending error.
 * @exception OSError from close().
 */

int sp_fd_close(int fd);

/**
 * @brief Reads at most len bytes, restarting after a signal.
 *
 * @param fd   Descriptor.
 * @param buf  Destination.
 * @param len  Capacity of buf.
 * @return The number of bytes read, 0 at end of file, or -1 with a pending
 *         error.
 * @exception OSError from read().
 * @exception KeyboardInterrupt when SIGINT arrived while blocked.
 */

ssize_t sp_fd_read(int fd, void *buf, size_t len);

/**
 * @brief Reads a descriptor up to end of file.
 *
 * @param fd  Descriptor.
 * @return The content; NULL with a pending error.
 * @exception OSError from read().
 * @exception KeyboardInterrupt when SIGINT arrived while blocked.
 */

struct sp_bytes *sp_fd_read_all(int fd);

/**
 * @brief Writes every byte, restarting after signals and short writes.
 *
 * @param fd    Descriptor.
 * @param data  Bytes to write.
 * @param len   Number of bytes.
 * @return 0, or -1 with a pending error.
 * @exception OSError from write() (BrokenPipeError, ...).
 * @exception KeyboardInterrupt when SIGINT arrived while blocked.
 */

int sp_fd_write_all(int fd, const void *data, size_t len);

/**
 * @brief Flushes a descriptor to stable storage.
 *
 * @param fd  Descriptor.
 * @return 0, or -1 with a pending error.
 * @exception OSError from fsync().
 */

int sp_fd_fsync(int fd);

/**
 * @brief Changes the permission bits of an open file.
 *
 * @param fd    Descriptor.
 * @param mode  New permission bits.
 * @return 0, or -1 with a pending error.
 * @exception OSError from fchmod().
 */

int sp_fd_chmod(int fd, int mode);

/**
 * @brief Sets the size of an open file.
 *
 * @param fd    Descriptor.
 * @param size  New size in bytes.
 * @return 0, or -1 with a pending error.
 * @exception OSError from ftruncate().
 */

int sp_fd_truncate(int fd, int64_t size);

/**
 * @brief Examines an open file.
 *
 * @param fd   Descriptor.
 * @param out  Receives the result.
 * @return 0, or -1 with a pending error.
 * @exception OSError from fstat().
 */

int sp_fd_stat(int fd, struct sp_stat *out);

/**
 * @brief Wraps a descriptor in a stream; the stream then owns it.
 *
 * @param fd    Descriptor.
 * @param mode  Mode string, as sp_fs_open().
 * @return The stream; NULL with a pending error (the descriptor stays open).
 * @exception OSError from fdopen().
 */

FILE *sp_fd_fdopen(int fd, const char *mode);

/**
 * @brief Takes or releases an advisory lock on the whole open file (flock).
 *
 * Without LOCK_NB the call waits, and is restarted after a signal other
 * than SIGINT.
 *
 * @param fd  Descriptor.
 * @param op  LOCK_SH, LOCK_EX or LOCK_UN, optionally with LOCK_NB.
 * @return 0, or -1 with a pending error.
 * @exception BlockingIOError when LOCK_NB is set and the lock is held.
 * @exception OSError from flock().
 * @exception KeyboardInterrupt when SIGINT arrived while waiting.
 */

int sp_fd_flock(int fd, int op);

/**
 * @brief Takes or releases a POSIX record lock on the whole file (lockf).
 *
 * @param fd  Descriptor.
 * @param op  LOCK_SH, LOCK_EX or LOCK_UN, optionally with LOCK_NB.
 * @return 0, or -1 with a pending error.
 * @exception BlockingIOError or PermissionError when LOCK_NB is set and the
 *            lock is held.
 * @exception OSError from fcntl().
 * @exception KeyboardInterrupt when SIGINT arrived while waiting.
 */

int sp_fd_lockf(int fd, int op);

/**
 * @brief Flushes a directory to disk, so that a rename in it survives a crash.
 *
 * @param path  Directory.
 * @return 0, or -1 with a pending error.
 * @exception OSError from open() or fsync().
 */

int sp_fs_fsync_dir(const char *path);

/**
 * @brief Reads one line of text from a stream, of any length.
 *
 * The line keeps its final "\n"; "\r\n" and "\r" are returned as "\n". The
 * bytes are not checked to be UTF-8.
 *
 * @param stream  Stream to read.
 * @return The line; NULL at end of file, and NULL with a pending error.
 * @exception OSError from the read.
 * @exception KeyboardInterrupt when SIGINT arrived while blocked.
 */

char *sp_file_readline(FILE *stream);

/**
 * @brief Reads a stream up to end of file, as bytes.
 *
 * @param stream  Stream to read.
 * @return The content; NULL with a pending error.
 * @exception OSError from the read.
 * @exception KeyboardInterrupt when SIGINT arrived while blocked.
 */

struct sp_bytes *sp_file_read_all(FILE *stream);

/**
 * @brief Reads the whole standard input as UTF-8 text, newlines translated.
 *
 * @return The text; NULL with a pending error.
 * @exception OSError from the read.
 * @exception UnicodeDecodeError on malformed UTF-8.
 * @exception KeyboardInterrupt when SIGINT arrived while blocked.
 */

char *sp_stdin_read(void);

/**
 * @brief Writes a string to a stream.
 *
 * @param stream  Destination.
 * @param text    Text to write.
 * @return 0, or -1 with a pending error.
 * @exception OSError from the write (BrokenPipeError, ...).
 */

int sp_file_write(FILE *stream, const char *text);

/**
 * @brief Flushes the buffer of a stream.
 *
 * @param stream  Stream to flush.
 * @return 0, or -1 with a pending error.
 * @exception OSError from the write.
 */

int sp_file_flush(FILE *stream);

/**
 * @brief Flushes a stream and its file to stable storage.
 *
 * @param stream  Stream to flush.
 * @return 0, or -1 with a pending error.
 * @exception OSError from the write or fsync().
 */

int sp_file_sync(FILE *stream);

/**
 * @brief Closes a stream, reporting a failed final flush.
 *
 * @param stream  Stream to close.
 * @return 0, or -1 with a pending error.
 * @exception OSError from the write or close().
 */

int sp_file_close(FILE *stream);

/**
 * @brief Writes a formatted line to the standard output: the text and "\n".
 *
 * @param fmt  printf format, followed by its arguments.
 */

void sp_print(const char *fmt, ...) SP_PRINTF(1, 2);

/**
 * @brief Writes a formatted line to the standard error stream.
 *
 * @param fmt  printf format, followed by its arguments.
 */

void sp_eprint(const char *fmt, ...) SP_PRINTF(1, 2);

/**
 * @brief Creates a directory, as the mkdir method of a path object.
 *
 * Missing parents are created with mode 0777 less the umask, whatever mode
 * is given for the directory itself.
 *
 * @param path      Directory to create.
 * @param mode      Permission bits (0777 by default), less the umask.
 * @param parents   Create missing parents.
 * @param exist_ok  Accept an existing directory.
 * @return 0, or -1 with a pending error.
 * @exception FileExistsError when it exists and exist_ok is false, or is
 *            not a directory.
 * @exception FileNotFoundError when a parent is missing and parents is false.
 * @exception OSError from mkdir().
 */

int sp_fs_mkdir(const char *path, int mode, bool parents, bool exist_ok);

/**
 * @brief Creates a directory and its missing parents (makedirs).
 *
 * @param path      Directory to create.
 * @param mode      Permission bits of the last directory (0777 by default).
 * @param exist_ok  Accept an existing directory.
 * @return 0, or -1 with a pending error.
 * @exception FileExistsError when it exists and exist_ok is false.
 * @exception OSError from mkdir().
 */

int sp_fs_makedirs(const char *path, int mode, bool exist_ok);

/**
 * @brief Names of the entries of a directory, in the order the system gives them.
 *
 * "." and ".." are left out. The order is arbitrary: sort for a stable one.
 *
 * @param path  Directory; "" is the current one.
 * @return The names; NULL with a pending error.
 * @exception OSError from opendir() (FileNotFoundError, NotADirectoryError, ...).
 */

struct sp_strv *sp_fs_listdir(const char *path);

/**
 * @brief Paths of the entries of a directory: the directory joined to each name.
 *
 * Same order as sp_fs_listdir(); the paths are in the form of sp_path_pure().
 *
 * @param path  Directory.
 * @return The paths; NULL with a pending error.
 * @exception OSError from opendir().
 */

struct sp_strv *sp_fs_iterdir(const char *path);

/** One entry of a directory, as listed by sp_fs_scandir(). */

struct sp_dirent {
	const char *name;
	const char *path;	/**< The scanned directory joined to the name. */
	bool is_dir;		/**< A directory itself, not a link to one. */
	bool is_file;		/**< A regular file itself, not a link to one. */
	bool is_symlink;
	uint64_t ino;
};

/**
 * @brief Lists a directory with the type of each entry.
 *
 * @param path  Directory; "" is the current one.
 * @return A vector of struct sp_dirent *, in system order; NULL with a
 *         pending error.
 * @exception OSError from opendir().
 */

struct sp_vec *sp_fs_scandir(const char *path);

/**
 * @brief Whether an entry is a directory.
 *
 * @param entry   Entry from sp_fs_scandir().
 * @param follow  Look through a symbolic link.
 * @return true for a directory; false for a dangling link.
 */

bool sp_dirent_is_dir(const struct sp_dirent *entry, bool follow);

/**
 * @brief Whether an entry is a regular file.
 *
 * @param entry   Entry from sp_fs_scandir().
 * @param follow  Look through a symbolic link.
 * @return true for a regular file; false for a dangling link.
 */

bool sp_dirent_is_file(const struct sp_dirent *entry, bool follow);

/**
 * @brief Examines an entry.
 *
 * @param entry   Entry from sp_fs_scandir().
 * @param follow  Look through a symbolic link.
 * @param out     Receives the result.
 * @return 0, or -1 with a pending error.
 * @exception OSError from stat().
 */

int sp_dirent_stat(const struct sp_dirent *entry, bool follow, struct sp_stat *out);

/** One directory visited by a tree walk. */

struct sp_walk_entry {
	const char *dirpath;		/**< The directory, starting with the walk's top. */
	struct sp_strv *dirnames;	/**< Its sub-directories, links to directories included. */
	struct sp_strv *filenames;	/**< Everything else in it. */
};

/**
 * @brief Called for each directory of a walk, before its sub-directories.
 *
 * The callback may remove or reorder items of entry->dirnames: only the
 * names left are descended into.
 *
 * @param ctx    Caller's context.
 * @param entry  Directory being visited.
 * @return 0 to go on, 1 to stop the walk, -1 with a pending error to abort it.
 */

typedef int (*sp_walk_fn)(void *ctx, struct sp_walk_entry *entry);

/**
 * @brief Walks a directory tree top-down and returns every directory visited.
 *
 * Directories that cannot be listed are skipped silently, a top that is not
 * a directory gives an empty result, and the order inside a directory is the
 * system's. Links to directories are listed in dirnames but only descended
 * into with followlinks.
 *
 * @param top          Root of the walk.
 * @param followlinks  Descend into symbolic links to directories.
 * @return A vector of struct sp_walk_entry *; NULL with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived.
 */

struct sp_vec *sp_fs_walk(const char *top, bool followlinks);

/**
 * @brief Walks a tree without entering directories of the given names.
 *
 * The pruned names are removed from each dirnames, as
 * `dirs[:] = [d for d in dirs if d not in skip]` does at each step.
 *
 * @param top          Root of the walk.
 * @param followlinks  Descend into symbolic links to directories.
 * @param skip         Directory names to prune; may be NULL.
 * @return A vector of struct sp_walk_entry *; NULL with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived.
 */

struct sp_vec *sp_fs_walk_skip(const char *top, bool followlinks, const struct sp_set *skip);

/**
 * @brief Walks a tree, handing each directory to a callback that may prune it.
 *
 * @param top          Root of the walk.
 * @param followlinks  Descend into symbolic links to directories.
 * @param visit        Callback.
 * @param ctx          Context of the callback.
 * @return 0 when the walk ended or was stopped, -1 with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived; and whatever visit raises.
 */

int sp_fs_walk_each(const char *top, bool followlinks, sp_walk_fn visit, void *ctx);

/**
 * @brief Removes an empty directory.
 *
 * @param path  Directory.
 * @return 0, or -1 with a pending error.
 * @exception OSError from rmdir() (errno ENOTEMPTY when not empty).
 */

int sp_fs_rmdir(const char *path);

/**
 * @brief Removes a directory tree.
 *
 * Symbolic links inside the tree are removed, not followed.
 *
 * @param path           Directory to remove.
 * @param ignore_errors  Remove what can be and never fail.
 * @return 0, or -1 with a pending error.
 * @exception OSError from the first failing call; "Cannot call rmtree on a
 *            symbolic link" when path is one.
 */

int sp_fs_rmtree(const char *path, bool ignore_errors);

/**
 * @brief Removes a file or a symbolic link.
 *
 * @param path  Entry to remove.
 * @return 0, or -1 with a pending error.
 * @exception OSError from unlink() (FileNotFoundError, IsADirectoryError, ...).
 */

int sp_fs_remove(const char *path);

/**
 * @brief Removes a file or a symbolic link, optionally accepting its absence.
 *
 * @param path        Entry to remove.
 * @param missing_ok  A missing entry is not an error.
 * @return 0, or -1 with a pending error.
 * @exception OSError from unlink().
 */

int sp_fs_unlink(const char *path, bool missing_ok);

/**
 * @brief Renames a file or a directory.
 *
 * @param src  Current path.
 * @param dst  New path; an existing file is replaced.
 * @return 0, or -1 with a pending error.
 * @exception OSError from rename(), with the message "...: 'src' -> 'dst'".
 *            The errno is in the payload ("errno"), not in sp_err_errno().
 */

int sp_fs_rename(const char *src, const char *dst);

/**
 * @brief Renames src over dst, replacing it atomically.
 *
 * @param src  Current path.
 * @param dst  Destination.
 * @return 0, or -1 with a pending error.
 * @exception OSError as sp_fs_rename().
 */

int sp_fs_replace(const char *src, const char *dst);

/**
 * @brief Copies the content of a file; permissions are not copied.
 *
 * @param src  Source file; a symbolic link is followed.
 * @param dst  Destination file, replaced when it exists.
 * @return 0, or -1 with a pending error.
 * @exception SameFileError "'a' and 'b' are the same file".
 * @exception OSError from open(), read() or write().
 */

int sp_fs_copyfile(const char *src, const char *dst);

/**
 * @brief Copies a file and its permission bits.
 *
 * @param src  Source file.
 * @param dst  Destination file, or a directory to copy into.
 * @return The path written; NULL with a pending error.
 * @exception OSError as sp_fs_copyfile().
 */

char *sp_fs_copy(const char *src, const char *dst);

/**
 * @brief Copies a file with its permission bits, times and extended attributes.
 *
 * @param src  Source file.
 * @param dst  Destination file, or a directory to copy into.
 * @return The path written; NULL with a pending error.
 * @exception OSError as sp_fs_copyfile().
 */

char *sp_fs_copy2(const char *src, const char *dst);

/** Options of sp_fs_copytree(); a NULL pointer or a zeroed struct gives the defaults. */

struct sp_copytree_opts {
	bool symlinks;			/**< Copy links as links instead of their target. */
	bool dirs_exist_ok;		/**< Merge into existing directories. */
	bool ignore_dangling_symlinks;	/**< Skip links whose target is missing. */
	const struct sp_strv *ignore;	/**< Glob patterns of names left out. */
};

/**
 * @brief Copies a directory tree, files being copied as sp_fs_copy2() does.
 *
 * The copy goes on after a failure; what failed is reported at the end.
 *
 * @param src   Source directory.
 * @param dst   Destination directory, created with its parents.
 * @param opts  Options, or NULL.
 * @return dst; NULL with a pending error.
 * @exception OSError when src cannot be listed or dst cannot be created
 *            (FileExistsError unless dirs_exist_ok).
 * @exception ShutilError with the list "[('src', 'dst', 'reason'), ...]" of
 *            entries that could not be copied.
 * @exception KeyboardInterrupt when SIGINT arrived.
 */

char *sp_fs_copytree(const char *src, const char *dst, const struct sp_copytree_opts *opts);

/**
 * @brief Moves a file or a directory, across file systems if needed.
 *
 * When dst is an existing directory the source is moved inside it.
 *
 * @param src  Source.
 * @param dst  Destination.
 * @return The final path; NULL with a pending error.
 * @exception ShutilError "Destination path '...' already exists", or
 *            "Cannot move a directory '...' into itself '...'.".
 * @exception OSError from the copy or the removal.
 */

char *sp_fs_move(const char *src, const char *dst);

/**
 * @brief Creates a symbolic link.
 *
 * @param target  What the link points to.
 * @param link    Path of the link to create.
 * @return 0, or -1 with a pending error.
 * @exception OSError from symlink(), with the message "...: 'target' -> 'link'".
 */

int sp_fs_symlink(const char *target, const char *link);

/**
 * @brief Reads the target of a symbolic link.
 *
 * @param path  Link to read.
 * @return The target as stored; NULL with a pending error.
 * @exception OSError from readlink() (errno EINVAL when not a link).
 */

char *sp_fs_readlink(const char *path);

/** Space of a file system, in bytes. */

struct sp_disk_usage {
	int64_t total;
	int64_t used;
	int64_t free;	/**< Available to an unprivileged user. */
};

/**
 * @brief Measures the file system that holds a path.
 *
 * @param path  Any path on the file system.
 * @param out   Receives the result.
 * @return 0, or -1 with a pending error.
 * @exception OSError from statvfs().
 */

int sp_fs_disk_usage(const char *path, struct sp_disk_usage *out);

/**
 * @brief Finds an executable as the shell would.
 *
 * A command with a directory part is only checked in that directory.
 *
 * @param cmd   Command name.
 * @param path  Search path, ":"-separated; NULL reads $PATH.
 * @return The path of the executable, or NULL when there is none (no error).
 */

char *sp_fs_which(const char *cmd, const char *path);

/**
 * @brief Matches a name against a shell pattern: "*", "?", "[seq]", "[!seq]".
 *
 * The whole name must match; "*" also matches "/" and a leading dot. A "["
 * without its "]" is an ordinary character. Characters are code points.
 *
 * @param name     Text to test.
 * @param pattern  Shell pattern.
 * @return true on a match.
 */

bool sp_fnmatch(const char *name, const char *pattern);

/**
 * @brief Case-sensitive form of sp_fnmatch(); the same thing on this platform.
 *
 * @param name     Text to test.
 * @param pattern  Shell pattern.
 * @return true on a match.
 */

bool sp_fnmatchcase(const char *name, const char *pattern);

/**
 * @brief Keeps the names that match a shell pattern, in their order.
 *
 * @param names    Candidates.
 * @param pattern  Shell pattern.
 * @return The matching names.
 */

struct sp_strv *sp_fnmatch_filter(const struct sp_strv *names, const char *pattern);

/**
 * @brief Expands a path pattern into the existing paths that match it.
 *
 * Names starting with a dot only match a pattern component that starts with
 * a dot. With recursive, a "**" component matches any depth of directories,
 * links to directories included. Results come in the system's directory
 * order, which is arbitrary: sort them where the order matters. Unreadable
 * directories match nothing.
 *
 * @param pattern    Path pattern, relative to the current directory unless absolute.
 * @param recursive  Give "**" its recursive meaning.
 * @return The matching paths, written as the pattern is (relative patterns
 *         give relative paths); NULL with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived.
 */

struct sp_strv *sp_glob(const char *pattern, bool recursive);

/**
 * @brief Escapes "*", "?" and "[" so a path matches only itself in sp_glob().
 *
 * @param path  Literal path.
 * @return The pattern, each special character wrapped in "[]".
 */

char *sp_glob_escape(const char *path);

/**
 * @brief Whether a string holds one of the pattern characters "*", "?", "[".
 *
 * @param text  String to test.
 * @return true when it is a pattern.
 */

bool sp_glob_has_magic(const char *text);

/**
 * @brief Expands a relative pattern below a directory, as the glob method of
 *        a path object.
 *
 * Unlike sp_glob(), names starting with a dot match "*", "**" is always
 * recursive and does not descend into links to directories. Results are
 * paths starting with dir in the form of sp_path_pure(), in the system's
 * directory order: use sp_path_sort() where the original sorted them.
 *
 * @param dir      Directory to search.
 * @param pattern  Relative pattern.
 * @return The matching paths; NULL with a pending error.
 * @exception ValueError "Unacceptable pattern: ''", or "Invalid pattern:
 *            '**' can only be an entire path component".
 * @exception NotImplementedError "Non-relative patterns are unsupported".
 * @exception KeyboardInterrupt when SIGINT arrived.
 */

struct sp_strv *sp_fs_glob(const char *dir, const char *pattern);

/**
 * @brief sp_fs_glob() with "**" + "/" in front of the pattern: every depth.
 *
 * sp_fs_rglob(dir, "*") lists everything below dir, each directory's
 * entries together, parents before children.
 *
 * @param dir      Directory to search.
 * @param pattern  Relative pattern.
 * @return The matching paths; NULL with a pending error.
 * @exception ValueError, NotImplementedError, KeyboardInterrupt as sp_fs_glob().
 */

struct sp_strv *sp_fs_rglob(const char *dir, const char *pattern);

/**
 * @brief Directory for temporary files.
 *
 * The first usable of $TMPDIR, $TEMP, $TMP, /tmp, /var/tmp, /usr/tmp and the
 * current directory; the answer is kept for the life of the process.
 *
 * @return The directory; NULL with a pending error.
 * @exception FileNotFoundError "No usable temporary directory found in [...]".
 */

char *sp_fs_gettempdir(void);

/**
 * @brief Creates a private directory (mode 0700) with a unique name.
 *
 * @param prefix  Start of the name; NULL is "tmp".
 * @param suffix  End of the name; NULL is "".
 * @param dir     Where to create it; NULL is sp_fs_gettempdir().
 * @return Its absolute path; NULL with a pending error.
 * @exception OSError from mkdir().
 */

char *sp_fs_mkdtemp(const char *prefix, const char *suffix, const char *dir);

/**
 * @brief Creates and opens a private file (mode 0600) with a unique name.
 *
 * @param prefix  Start of the name; NULL is "tmp".
 * @param suffix  End of the name; NULL is "".
 * @param dir     Where to create it; NULL is sp_fs_gettempdir().
 * @param path    Receives the absolute path of the file.
 * @return A descriptor open for reading and writing, or -1 with a pending error.
 * @exception OSError from open().
 */

int sp_fs_mkstemp(const char *prefix, const char *suffix, const char *dir, char **path);

/**
 * @brief sp_fs_mkstemp() wrapped in a stream open for reading and writing.
 *
 * The file is not removed when the stream is closed.
 *
 * @param prefix  Start of the name; NULL is "tmp".
 * @param suffix  End of the name; NULL is "".
 * @param dir     Where to create it; NULL is sp_fs_gettempdir().
 * @param path    Receives the absolute path of the file.
 * @return The stream; NULL with a pending error.
 * @exception OSError from open().
 */

FILE *sp_fs_named_tempfile(const char *prefix, const char *suffix, const char *dir, char **path);

/**
 * @brief Value of an environment variable.
 *
 * @param name  Variable name.
 * @param dflt  Returned when the variable is not set; may be NULL.
 * @return A copy of the value (possibly ""), or dflt.
 */

const char *sp_env_get(const char *name, const char *dflt);

/**
 * @brief Whether an environment variable is set, even to "".
 *
 * @param name  Variable name.
 * @return true when set.
 */

bool sp_env_has(const char *name);

/**
 * @brief Sets an environment variable.
 *
 * @param name   Variable name.
 * @param value  New value.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "illegal environment variable name" for an empty
 *            name or one with "=".
 * @exception OSError from setenv().
 */

int sp_env_set(const char *name, const char *value);

/**
 * @brief Sets an environment variable unless it is already set.
 *
 * @param name   Variable name.
 * @param value  Value given when the variable is not set.
 * @return The value now in effect; NULL with a pending error.
 * @exception ValueError, OSError as sp_env_set().
 */

const char *sp_env_setdefault(const char *name, const char *value);

/**
 * @brief Removes an environment variable.
 *
 * @param name  Variable name.
 * @return true when it was set.
 */

bool sp_env_unset(const char *name);

/**
 * @brief Snapshot of the whole environment.
 *
 * @return A new dict of name to str value, in the order of the environment.
 */

sp_val *sp_environ(void);

/**
 * @brief Converts an environment dict to "NAME=value" strings for a child process.
 *
 * @param env  Dict of name to value; values that are not str are converted.
 * @return The strings, in the dict's order; pass sp_strv_to_argv() of them
 *         to execve().
 */

struct sp_strv *sp_env_to_envp(const sp_val *env);

/**
 * @brief Current working directory.
 *
 * @return The directory; NULL with a pending error.
 * @exception FileNotFoundError when it no longer exists.
 */

char *sp_fs_getcwd(void);

/**
 * @brief Changes the current working directory.
 *
 * @param path  New directory.
 * @return 0, or -1 with a pending error.
 * @exception OSError from chdir().
 */

int sp_fs_chdir(const char *path);

/**
 * @brief Process identifier.
 *
 * @return The pid.
 */

int64_t sp_os_getpid(void);

/**
 * @brief Identifier of the parent process.
 *
 * @return The parent's pid.
 */

int64_t sp_os_getppid(void);

/**
 * @brief Real user identifier of the process.
 *
 * @return The uid.
 */

int64_t sp_os_getuid(void);

/**
 * @brief Login name of the user.
 *
 * The first non-empty of $LOGNAME, $USER, $LNAME and $USERNAME, then the
 * password database entry of the real uid.
 *
 * @return The name; NULL with a pending error.
 * @exception KeyError "getpwuid(): uid not found: N".
 */

char *sp_os_username(void);

/**
 * @brief Network name of the machine.
 *
 * @return The node name, "" when unknown.
 */

char *sp_os_hostname(void);

/**
 * @brief Number of processors online.
 *
 * @return The count, or 0 when it cannot be determined.
 */

int64_t sp_os_cpu_count(void);

/**
 * @brief Name of the operating system kernel, "Linux".
 *
 * @return The system name.
 */

char *sp_os_system(void);

/**
 * @brief Release of the running kernel, such as "6.8.0-45-generic".
 *
 * @return The release.
 */

char *sp_os_release(void);

/**
 * @brief Hardware name of the machine, such as "x86_64".
 *
 * @return The machine name.
 */

char *sp_os_machine(void);

/**
 * @brief One-line identification of the platform.
 *
 * @return "Linux-<release>-<machine>-with-glibc<version>".
 */

char *sp_os_platform(void);

#endif
