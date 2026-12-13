/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the path, file, directory, glob and environment functions. The
 * expected strings are the reference output; the file-system checks run in
 * a private temporary directory.
 */

#include <stdlib.h>

#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Gives the pending error as "Type: message" and clears it.
 *
 * @return The formatted error, or "no error".
 */

static const char *take_err(void)
{
	const char *out = sp_err() ? sp_err_format() : "no error";

	sp_err_clear();

	return out;
}

/**
 * @brief Joins a list of strings with "|" so that it compares as one string.
 *
 * @param v  List; NULL gives "(null)".
 * @return The joined text.
 */

static const char *flat(const struct sp_strv *v)
{
	return v ? sp_join("|", v) : "(null)";
}

/**
 * @brief A list sorted, then flattened, for results whose order is the system's.
 *
 * @param v  List; NULL gives "(null)".
 * @return The joined text.
 */

static const char *sorted(const struct sp_strv *v)
{
	return v ? flat(sp_strv_sorted(v)) : "(null)";
}

/**
 * @brief join, split, splitext and normpath on edge cases.
 */

static void test_ospath(void)
{
	char *head, *tail, *root, *ext;

	SP_EXPECT_STR(sp_path_join("a", "/b", "c", NULL), "/b/c");
	SP_EXPECT_STR(sp_path_join("a", "", NULL), "a/");
	SP_EXPECT_STR(sp_path_join("", "x", NULL), "x");
	SP_EXPECT_STR(sp_path_join("a/", "b", NULL), "a/b");

	sp_path_split("a/b/", &head, &tail);
	SP_EXPECT_STR(head, "a/b");
	SP_EXPECT_STR(tail, "");
	SP_EXPECT_STR(sp_path_dirname("//a"), "//");
	SP_EXPECT_STR(sp_path_dirname("///a/b"), "///a");
	SP_EXPECT_STR(sp_path_dirname("a/b//"), "a/b");
	SP_EXPECT_STR(sp_path_basename("a"), "a");
	SP_EXPECT_STR(sp_path_dirname("a"), "");

	sp_path_splitext(".bashrc", &root, &ext);
	SP_EXPECT_STR(root, ".bashrc");
	SP_EXPECT_STR(ext, "");
	sp_path_splitext("..x.c", &root, &ext);
	SP_EXPECT_STR(root, "..x");
	SP_EXPECT_STR(ext, ".c");
	sp_path_splitext("a/b.c/d", &root, &ext);
	SP_EXPECT_STR(ext, "");
	sp_path_splitext("a.", &root, &ext);
	SP_EXPECT_STR(ext, ".");
	sp_path_splitext("/x/.hidden.txt", &root, &ext);
	SP_EXPECT_STR(root, "/x/.hidden");

	SP_EXPECT_STR(sp_path_normpath(""), ".");
	SP_EXPECT_STR(sp_path_normpath("a/../.."), "..");
	SP_EXPECT_STR(sp_path_normpath("//a//b/./c/.."), "//a/b");
	SP_EXPECT_STR(sp_path_normpath("///a"), "/a");
	SP_EXPECT_STR(sp_path_normpath("../a/../../b"), "../../b");
	SP_EXPECT_STR(sp_path_normpath("/.."), "/");
	SP_EXPECT_STR(sp_path_normpath("./"), ".");

	SP_EXPECT_STR(sp_path_relpath("/a/b/c", "/a/d"), "../b/c");
	SP_EXPECT_STR(sp_path_relpath("/a", "/a"), ".");
	SP_EXPECT(!sp_path_relpath("", NULL));
	SP_EXPECT_STR(take_err(), "ValueError: no path specified");
	SP_EXPECT_STR(sp_path_commonpath(sp_strv_of("/a/b/c", "/a/b/d", "/a/bc", NULL)), "/a");
	SP_EXPECT_STR(sp_path_commonpath(sp_strv_of("a/./b", "a/b/c", NULL)), "a/b");
	SP_EXPECT(!sp_path_commonpath(sp_strv_of("/a", "b", NULL)));
	SP_EXPECT_STR(take_err(), "ValueError: Can't mix absolute and relative paths");
	SP_EXPECT(!sp_path_commonpath(sp_strv_new()));
	SP_EXPECT_STR(take_err(), "ValueError: commonpath() arg is an empty sequence");
	SP_EXPECT_STR(sp_path_commonprefix(sp_strv_of("interspecies", "interstellar", NULL)), "inters");
	SP_EXPECT_STR(sp_path_commonprefix(sp_strv_of("\xC3\xA9" "a", "\xC3\xA8" "b", NULL)), "");

	setenv("SPV", "val", 1);
	unsetenv("SPNONE");
	SP_EXPECT_STR(sp_path_expandvars("$SPV/${SPV}x/$SPNONE/${SPNONE}/$/${SPV"),
		      "val/valx/$SPNONE/${SPNONE}/$/${SPV");
	setenv("HOME", "/home/u/", 1);
	SP_EXPECT_STR(sp_path_expanduser("~/x"), "/home/u/x");
	SP_EXPECT_STR(sp_path_expanduser("~"), "/home/u");
	SP_EXPECT_STR(sp_path_expanduser("~nosuchuserzz/x"), "~nosuchuserzz/x");
	SP_EXPECT_STR(sp_path_expanduser("a~"), "a~");
}

/**
 * @brief The path object views: pure form, parent, name, suffixes, parts.
 */

static void test_pure(void)
{
	SP_EXPECT_STR(sp_path_pure("a//b/./c/"), "a/b/c");
	SP_EXPECT_STR(sp_path_pure("//a/b"), "//a/b");
	SP_EXPECT_STR(sp_path_pure("///a"), "/a");
	SP_EXPECT_STR(sp_path_pure(""), ".");
	SP_EXPECT_STR(sp_path_parent("a/.."), "a");
	SP_EXPECT_STR(sp_path_parent("/"), "/");
	SP_EXPECT_STR(sp_path_parent("//a"), "//");
	SP_EXPECT_STR(flat(sp_path_parents("a//b/./c/")), "a/b|a|.");
	SP_EXPECT_STR(flat(sp_path_parts("//a/b")), "//|a|b");
	SP_EXPECT_STR(flat(sp_path_parts("/")), "/");
	SP_EXPECT_STR(sp_path_name("a/.."), "..");
	SP_EXPECT_STR(sp_path_name("/"), "");
	SP_EXPECT_STR(sp_path_stem("a.tar.gz"), "a.tar");
	SP_EXPECT_STR(flat(sp_path_suffixes("a.tar.gz")), ".tar|.gz");
	SP_EXPECT_STR(sp_path_stem("a."), "a.");
	SP_EXPECT_STR(sp_path_stem("..b"), ".");
	SP_EXPECT_STR(sp_path_suffix("..b"), ".b");
	SP_EXPECT_STR(flat(sp_path_suffixes("..b")), "");
	SP_EXPECT_STR(sp_path_suffix(".bashrc"), "");
	SP_EXPECT_STR(sp_path_stem("x/y.z."), "y.z.");

	SP_EXPECT_STR(sp_path_with_suffix("a/b.txt", ".md"), "a/b.md");
	SP_EXPECT_STR(sp_path_with_suffix("a/b.txt", ""), "a/b");
	SP_EXPECT(!sp_path_with_suffix("a/b", "md"));
	SP_EXPECT_STR(take_err(), "ValueError: Invalid suffix 'md'");
	SP_EXPECT(!sp_path_with_suffix(".", ".x"));
	SP_EXPECT_STR(take_err(), "ValueError: PosixPath('.') has an empty name");
	SP_EXPECT_STR(sp_path_with_name("a/b.txt", "c"), "a/c");
	SP_EXPECT(!sp_path_with_name("a/b", "x/y"));
	SP_EXPECT_STR(take_err(), "ValueError: Invalid name 'x/y'");
	SP_EXPECT(!sp_path_with_name("a/b", "."));
	SP_EXPECT_STR(take_err(), "ValueError: Invalid name '.'");
	SP_EXPECT_STR(sp_path_with_stem("a/b.txt", "z"), "a/z.txt");

	SP_EXPECT_STR(sp_path_relative_to("/a/b/c", "/a"), "b/c");
	SP_EXPECT_STR(sp_path_relative_to("/a/b", "/a/b"), ".");
	SP_EXPECT_STR(sp_path_relative_to("a", "."), "a");
	SP_EXPECT(!sp_path_relative_to("/a/b", "/c"));
	SP_EXPECT_STR(take_err(), "ValueError: '/a/b' is not in the subpath of '/c'");
	SP_EXPECT(!sp_path_relative_to("a/b", "/a"));
	SP_EXPECT_STR(take_err(), "ValueError: 'a/b' is not in the subpath of '/a'");
	SP_EXPECT(!sp_path_is_relative_to("/a/bc", "/a/b"));

	SP_EXPECT(sp_path_match("a/b.c", "*.c"));
	SP_EXPECT(sp_path_match("/a/b/c.c", "b/*.c"));
	SP_EXPECT(!sp_path_match("/a/b/c.c", "/b/*.c"));
	SP_EXPECT(sp_path_match("/a/b.c", "/*/*.c"));
	SP_EXPECT(sp_path_match("a/b", "*"));
	SP_EXPECT(!sp_path_match("a/b", "a/*/b"));
	SP_EXPECT(sp_path_match("x.c", "**.c"));
	SP_EXPECT(!sp_path_match("a", "") && sp_err_is(&ValueError));
	sp_err_clear();

	SP_EXPECT_STR(sp_path_as_uri("/a b/\xC3\xA9"), "file:///a%20b/%C3%A9");
	{
		struct sp_strv *v = sp_strv_of("a-b", "a/b", "a.b", "a", NULL);

		sp_path_sort(v);
		SP_EXPECT_STR(flat(v), "a|a/b|a-b|a.b");
	}
}

/**
 * @brief fnmatch translation corner cases.
 */

static void test_fnmatch(void)
{
	SP_EXPECT(sp_fnmatch("abc", "a*c"));
	SP_EXPECT(sp_fnmatch("a/c", "a*c"));
	SP_EXPECT(sp_fnmatch(".x", "*"));
	SP_EXPECT(!sp_fnmatch("a]", "[]]"));
	SP_EXPECT(sp_fnmatch("]", "[]]"));
	SP_EXPECT(sp_fnmatch("b", "[!a]"));
	SP_EXPECT(sp_fnmatch("[", "["));
	SP_EXPECT(!sp_fnmatch("a-", "[a-]"));
	SP_EXPECT(sp_fnmatch("-", "[a-]"));
	SP_EXPECT(!sp_fnmatch("ab", "[z-a]b"));
	SP_EXPECT(!sp_fnmatch("!", "[!]"));
	SP_EXPECT(sp_fnmatch("[!]", "[!]"));
	SP_EXPECT(sp_fnmatch("\xC3\xA9", "?"));
	SP_EXPECT(sp_fnmatch("a\nb", "a*b"));
	SP_EXPECT(sp_fnmatch("abc", "a[b-b]c"));
	SP_EXPECT(!sp_fnmatch("-", "[!-]"));
	SP_EXPECT(sp_fnmatch("c", "[a-c-e]"));
	SP_EXPECT(!sp_fnmatch("d", "[a-c-e]"));
	SP_EXPECT(sp_fnmatch("-", "[a-c-e]"));
	SP_EXPECT(!sp_fnmatchcase("Ab", "ab"));
	SP_EXPECT_STR(flat(sp_fnmatch_filter(sp_strv_of("a.c", "b.txt", "c.c", NULL), "*.c")),
		      "a.c|c.c");
	SP_EXPECT_STR(sp_glob_escape("a*b?[c]"), "a[*]b[?][[]c]");
}

/**
 * @brief Creates the tree the directory checks work on.
 */

static void make_tree(void)
{
	static const char *const files[] = {
		"a/1.txt", "a/b/2.txt", "a/b/c/3.c", "a/.h/4.txt", "a/.5.txt", "top.txt"
	};
	size_t i;

	SP_EXPECT(sp_fs_makedirs("a/b/c", 0, true) == 0);
	SP_EXPECT(sp_fs_mkdir("a/.h", 0, false, false) == 0);
	SP_EXPECT(sp_fs_mkdir("x", 0, false, false) == 0);

	for (i = 0; i < SP_ARRAY_LEN(files); i++)
		SP_EXPECT(sp_fs_write_text(files[i], "hi") == 0);

	SP_EXPECT(sp_fs_symlink("b", "a/lnk") == 0);
}

/**
 * @brief Collects the directories a walk visits as "dir:subdirs:files".
 *
 * @param walk  Result of a walk.
 * @return The sorted description.
 */

static const char *walk_text(const struct sp_vec *walk)
{
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = 0; walk && i < walk->len; i++) {
		const struct sp_walk_entry *e = static_cast<const struct sp_walk_entry*>(walk->items[i]);

		sp_strv_push(out, sp_fmt("%s:%s:%s", e->dirpath, sorted(e->dirnames),
					 sorted(e->filenames)));
	}

	return sorted(out);
}

/**
 * @brief glob, path globs and walks on the tree.
 */

static void test_glob_walk(void)
{
	struct sp_vec *walk;
	struct sp_strv *dirs;
	size_t i;

	SP_EXPECT_STR(sorted(sp_glob("a/*", false)), "a/1.txt|a/b|a/lnk");
	SP_EXPECT_STR(sorted(sp_glob("a/**/*.txt", true)), "a/1.txt|a/b/2.txt|a/lnk/2.txt");
	SP_EXPECT_STR(sorted(sp_glob("**", true)),
		      "a|a/1.txt|a/b|a/b/2.txt|a/b/c|a/b/c/3.c|a/lnk|a/lnk/2.txt|a/lnk/c|"
		      "a/lnk/c/3.c|top.txt|x");
	SP_EXPECT_STR(sorted(sp_glob("a/**", true)),
		      "a/|a/1.txt|a/b|a/b/2.txt|a/b/c|a/b/c/3.c|a/lnk|a/lnk/2.txt|a/lnk/c|"
		      "a/lnk/c/3.c");
	SP_EXPECT_STR(sorted(sp_glob("a/*/", false)), "a/b/|a/lnk/");
	SP_EXPECT_STR(flat(sp_glob("nothing*", false)), "");
	SP_EXPECT_STR(flat(sp_glob("top.txt", false)), "top.txt");
	SP_EXPECT_STR(flat(sp_glob("a/", false)), "a/");
	SP_EXPECT_STR(sorted(sp_glob("*/*.txt", false)), "a/1.txt");

	SP_EXPECT_STR(sorted(sp_fs_glob("a", "*")), "a/.5.txt|a/.h|a/1.txt|a/b|a/lnk");
	SP_EXPECT_STR(sorted(sp_fs_glob("a", "**/*.txt")), "a/.5.txt|a/.h/4.txt|a/1.txt|a/b/2.txt");
	SP_EXPECT_STR(sorted(sp_fs_glob("a", "**")), "a|a/.h|a/b|a/b/c");
	SP_EXPECT_STR(sorted(sp_fs_rglob(".", "*.c")), "a/b/c/3.c");
	SP_EXPECT_STR(sorted(sp_fs_glob("a", "*/")), "a/.h|a/b|a/lnk");
	SP_EXPECT_STR(sorted(sp_fs_glob("a", "b/../*.txt")), "a/b/../.5.txt|a/b/../1.txt");
	SP_EXPECT(!sp_fs_glob("a", ""));
	SP_EXPECT_STR(take_err(), "ValueError: Unacceptable pattern: ''");
	SP_EXPECT(!sp_fs_glob("a", "/x"));
	SP_EXPECT_STR(take_err(), "NotImplementedError: Non-relative patterns are unsupported");
	SP_EXPECT(!sp_fs_glob("a", "a**"));
	SP_EXPECT_STR(take_err(),
		      "ValueError: Invalid pattern: '**' can only be an entire path component");

	walk = sp_fs_walk("a", false);
	SP_EXPECT_STR(walk_text(walk), "a/.h::4.txt|a/b/c::3.c|a/b:c:2.txt|a:.h|b|lnk:.5.txt|1.txt");
	SP_EXPECT_STR(((struct sp_walk_entry *)walk->items[0])->dirpath, "a");
	dirs = sp_strv_new();
	walk = sp_fs_walk("a", true);

	for (i = 0; i < walk->len; i++)
		sp_strv_push(dirs, ((struct sp_walk_entry *)walk->items[i])->dirpath);

	SP_EXPECT_STR(sorted(dirs), "a|a/.h|a/b|a/b/c|a/lnk|a/lnk/c");
	walk = sp_fs_walk_skip("a", false, sp_set_of("b", NULL));
	SP_EXPECT_STR(walk_text(walk), "a/.h::4.txt|a:.h|lnk:.5.txt|1.txt");
	SP_EXPECT_INT(sp_fs_walk("nope", false)->len, 0);
	SP_EXPECT_STR(sorted(sp_fs_listdir("a")), ".5.txt|.h|1.txt|b|lnk");
	SP_EXPECT_STR(sorted(sp_fs_iterdir("./x/..//a/b")), "x/../a/b/2.txt|x/../a/b/c");
}

/**
 * @brief Reading and writing, newline translation and decoding errors.
 */

static void test_read_write(void)
{
	static const uint8_t crlf[] = "a\r\nb\rc\n\xC3\xA9z";
	struct sp_bytes *raw;
	struct sp_stat st;
	char *text;
	FILE *f;

	SP_EXPECT(sp_fs_write_bytes("crlf", crlf, sizeof(crlf) - 1) == 0);
	SP_EXPECT_STR(sp_fs_read_text("crlf"), "a\nb\nc\n\xC3\xA9z");
	SP_EXPECT_STR(sp_fs_read_text_ex("crlf", SP_DECODE_STRICT, true), "a\r\nb\rc\n\xC3\xA9z");
	SP_EXPECT_STR(sp_fs_read_text_limit("crlf", 3, SP_DECODE_STRICT), "a\nb");
	SP_EXPECT_STR(flat(sp_fs_read_lines("crlf", true)), "a\n|b\n|c\n|\xC3\xA9z");

	sp_fs_write_bytes("bad", "ab\xE2\x82", 4);
	SP_EXPECT(!sp_fs_read_text("bad"));
	SP_EXPECT_STR(take_err(), "UnicodeDecodeError: 'utf-8' codec can't decode bytes in "
		      "position 2-3: unexpected end of data");
	SP_EXPECT_STR(sp_fs_read_text_ex("bad", SP_DECODE_REPLACE, false), "ab\xEF\xBF\xBD");
	SP_EXPECT_STR(sp_fs_read_text_ex("bad", SP_DECODE_IGNORE, false), "ab");
	sp_fs_write_bytes("bad", "\xED\xA0\x80", 3);
	SP_EXPECT(!sp_fs_read_text("bad"));
	SP_EXPECT_STR(take_err(), "UnicodeDecodeError: 'utf-8' codec can't decode byte 0xed in "
		      "position 0: invalid continuation byte");
	SP_EXPECT_STR(sp_fs_read_text_ex("bad", SP_DECODE_REPLACE, false),
		      "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD");
	sp_fs_write_bytes("bad", "a\xE2\x82z", 4);
	sp_fs_read_text("bad");
	SP_EXPECT_STR(take_err(), "UnicodeDecodeError: 'utf-8' codec can't decode bytes in "
		      "position 1-2: invalid continuation byte");
	SP_EXPECT_STR(sp_fs_read_text_limit("bad", 1, SP_DECODE_STRICT), "a");

	sp_fs_write_bytes("nul", "a\0b", 3);
	raw = sp_fs_read_bytes("nul");
	SP_EXPECT(raw && raw->len == 3 && raw->data[1] == 0);
	SP_EXPECT_INT(sp_fs_read_bytes_limit("nul", 2)->len, 2);

	SP_EXPECT(sp_fs_append_text("log.jsonl", "{}\n") == 0 &&
		  sp_fs_append_text("log.jsonl", "{\"a\": 1}\n") == 0);
	SP_EXPECT_STR(sp_fs_read_text("log.jsonl"), "{}\n{\"a\": 1}\n");
	SP_EXPECT(sp_fs_write_text_atomic("state.json", "{\"v\": 2}", NULL) == 0);
	SP_EXPECT_STR(sp_fs_read_text("state.json"), "{\"v\": 2}");
	SP_EXPECT(sp_fs_stat("state.json", &st) == 0 && (st.mode & 0777) == 0600 && st.size == 8);
	SP_EXPECT(sp_fs_write_file("secret", "k", 1, O_WRONLY | O_CREAT | O_EXCL, 0600) == 0);
	SP_EXPECT(sp_fs_write_file("secret", "k", 1, O_WRONLY | O_CREAT | O_EXCL, 0600) < 0);
	SP_EXPECT_STR(take_err(), "FileExistsError: [Errno 17] File exists: 'secret'");

	SP_EXPECT(!sp_fs_open("nope", "r"));
	SP_EXPECT_STR(take_err(), "FileNotFoundError: [Errno 2] No such file or directory: 'nope'");
	SP_EXPECT(!sp_fs_open("a", "r"));
	SP_EXPECT_STR(take_err(), "IsADirectoryError: [Errno 21] Is a directory: 'a'");
	SP_EXPECT(!sp_fs_open("x", "q"));
	SP_EXPECT_STR(take_err(), "ValueError: invalid mode: 'q'");
	SP_EXPECT(!sp_fs_open("x", "rw"));
	SP_EXPECT_STR(take_err(), "ValueError: must have exactly one of create/read/write/append mode");

	f = sp_fs_open("crlf", "rb");
	SP_EXPECT_STR(sp_file_readline(f), "a\n");
	SP_EXPECT_STR(sp_file_readline(f), "b\n");
	SP_EXPECT_STR(sp_file_readline(f), "c\n");
	SP_EXPECT_STR(sp_file_readline(f), "\xC3\xA9z");
	SP_EXPECT(!sp_file_readline(f) && !sp_err());
	SP_EXPECT(sp_file_close(f) == 0);

	SP_EXPECT(sp_fs_truncate("crlf", 1) == 0 && sp_fs_getsize("crlf") == 1);
	SP_EXPECT(sp_fs_touch("new", 0, true) == 0 && sp_fs_is_file("new"));
	SP_EXPECT(sp_fs_touch("new", 0, false) < 0 && sp_err_is(&FileExistsError));
	sp_err_clear();
	text = sp_fs_read_text("missing");
	SP_EXPECT(!text && sp_err_is(&FileNotFoundError) && sp_err_errno() == 2);
	sp_err_clear();
}

/**
 * @brief Directory creation, removal, renames and copies with their errors.
 */

static void test_tree_ops(void)
{
	struct sp_stat st;
	int fd;

	SP_EXPECT(sp_fs_mkdir("a//", 0, false, false) < 0);
	SP_EXPECT_STR(take_err(), "FileExistsError: [Errno 17] File exists: 'a'");
	SP_EXPECT(sp_fs_mkdir("q/r", 0, false, false) < 0);
	SP_EXPECT_STR(take_err(), "FileNotFoundError: [Errno 2] No such file or directory: 'q/r'");
	SP_EXPECT(sp_fs_mkdir("top.txt", 0, false, true) < 0);
	SP_EXPECT_STR(take_err(), "FileExistsError: [Errno 17] File exists: 'top.txt'");
	SP_EXPECT(sp_fs_mkdir("q/r/s", 0700, true, false) == 0 && sp_fs_is_dir("q/r/s"));

	SP_EXPECT(sp_fs_rename("nope", "zz") < 0);
	SP_EXPECT_STR(take_err(), "FileNotFoundError: [Errno 2] No such file or directory: "
		      "'nope' -> 'zz'");
	SP_EXPECT(sp_fs_symlink("x", "top.txt") < 0);
	SP_EXPECT_STR(take_err(), "FileExistsError: [Errno 17] File exists: 'x' -> 'top.txt'");
	SP_EXPECT(sp_fs_unlink("nope/", false) < 0);
	SP_EXPECT_STR(take_err(), "FileNotFoundError: [Errno 2] No such file or directory: 'nope'");
	SP_EXPECT(sp_fs_unlink("nope", true) == 0);
	SP_EXPECT(sp_fs_rmdir("a") < 0);
	SP_EXPECT_STR(take_err(), "OSError: [Errno 39] Directory not empty: 'a'");

	SP_EXPECT(sp_fs_rmtree("nope", false) < 0);
	SP_EXPECT_STR(take_err(), "FileNotFoundError: [Errno 2] No such file or directory: 'nope'");
	SP_EXPECT(sp_fs_rmtree("top.txt", false) < 0);
	SP_EXPECT_STR(take_err(), "NotADirectoryError: [Errno 20] Not a directory: 'top.txt'");
	SP_EXPECT(sp_fs_rmtree("a/lnk", false) < 0);
	SP_EXPECT_STR(take_err(), "OSError: Cannot call rmtree on a symbolic link");
	SP_EXPECT(sp_fs_rmtree("nope", true) == 0 && !sp_err());

	SP_EXPECT(sp_fs_copyfile("top.txt", "top.txt") < 0);
	SP_EXPECT_STR(take_err(), "SameFileError: 'top.txt' and 'top.txt' are the same file");
	SP_EXPECT(sp_fs_copyfile("a", "q") < 0);
	SP_EXPECT_STR(take_err(), "IsADirectoryError: [Errno 21] Is a directory: 'a'");
	SP_EXPECT_STR(sp_fs_copy2("top.txt", "x"), "x/top.txt");
	SP_EXPECT(sp_fs_samefile("x/top.txt", "x/top.txt") && !sp_fs_samefile("x/top.txt", "top.txt"));

	{
		struct sp_copytree_opts opts = { .symlinks = true };

		SP_EXPECT_STR(sp_fs_copytree("a", "a2", &opts), "a2");
		SP_EXPECT_STR(sorted(sp_fs_listdir("a2")), ".5.txt|.h|1.txt|b|lnk");
		SP_EXPECT(sp_fs_is_link("a2/lnk") && sp_streq(sp_fs_readlink("a2/lnk"), "b"));
		SP_EXPECT(!sp_fs_copytree("a", "a2", &opts));
		SP_EXPECT_STR(take_err(), "FileExistsError: [Errno 17] File exists: 'a2'");
	}

	SP_EXPECT(!sp_fs_move("a2", "a2/b"));
	SP_EXPECT_STR(take_err(), "Error: Cannot move a directory 'a2' into itself 'a2/b'.");
	SP_EXPECT_STR(sp_fs_move("a2", "q"), "q/a2");
	SP_EXPECT(sp_fs_rmtree("q", false) == 0 && !sp_fs_exists("q"));

	{
		char *unused = NULL;

		fd = sp_fs_mkstemp("lk", ".tmp", ".", &unused);
	}
	SP_EXPECT(fd >= 0);
	SP_EXPECT(sp_fd_flock(fd, LOCK_EX | LOCK_NB) == 0 && sp_fd_flock(fd, LOCK_UN) == 0);
	SP_EXPECT(sp_fd_lockf(fd, LOCK_EX | LOCK_NB) == 0 && sp_fd_lockf(fd, LOCK_UN) == 0);
	SP_EXPECT(sp_fd_stat(fd, &st) == 0 && (st.mode & 0777) == 0600);
	sp_fd_close(fd);
	SP_EXPECT(sp_fs_chmod("top.txt", 0640) == 0 && sp_fs_stat("top.txt", &st) == 0 &&
		  (st.mode & 0777) == 0640);
	SP_EXPECT(sp_fs_lstat("a/lnk", &st) == 0 && S_ISLNK(st.mode));
	SP_EXPECT(sp_fs_lexists("a/lnk") && sp_fs_is_dir("a/lnk") && !sp_fs_is_file("a/lnk"));
}

/**
 * @brief Environment, which, temporary names and system facts.
 */

static void test_env_os(void)
{
	sp_val *env;
	struct sp_strv *envp;
	char *tmp;

	SP_EXPECT(sp_env_set("SP_T1", "v1") == 0);
	SP_EXPECT_STR(sp_env_get("SP_T1", NULL), "v1");
	SP_EXPECT_STR(sp_env_get("SP_T_NONE", "dflt"), "dflt");
	SP_EXPECT(sp_env_set("A=B", "x") < 0);
	SP_EXPECT_STR(take_err(), "ValueError: illegal environment variable name");
	SP_EXPECT_STR(sp_env_setdefault("SP_T1", "other"), "v1");
	env = sp_environ();
	SP_EXPECT_STR(spv_get_str(env, "SP_T1"), "v1");
	envp = sp_env_to_envp(spv_dict_of("A", spv_str("1"), "B", spv_int(2), NULL));
	SP_EXPECT_STR(flat(envp), "A=1|B=2");
	SP_EXPECT(sp_env_unset("SP_T1") && !sp_env_has("SP_T1") && !sp_env_unset("SP_T1"));

	SP_EXPECT_STR(sp_fs_which("sh", "/usr/bin:/bin"), "/usr/bin/sh");
	SP_EXPECT(!sp_fs_which("nosuchcmdzz", NULL) && !sp_err());
	SP_EXPECT(!sp_fs_which("./top.txt", NULL));

	tmp = sp_fs_gettempdir();
	SP_EXPECT(tmp && sp_path_isabs(tmp));
	SP_EXPECT(sp_os_getpid() > 0 && sp_os_cpu_count() > 0);
	SP_EXPECT_STR(sp_os_system(), "Linux");
	SP_EXPECT(sp_startswith(sp_os_platform(), "Linux-"));
	SP_EXPECT(!sp_empty(sp_os_username()));
}

/**
 * @brief Runs every test inside a private temporary directory.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	char *dir, *old;

	sp_init();
	old = sp_fs_getcwd();
	dir = sp_fs_mkdtemp("spfs-", NULL, NULL);
	SP_EXPECT(dir && sp_fs_is_dir(dir) && sp_fs_chdir(dir) == 0);
	SP_RUN(test_ospath);
	SP_RUN(test_pure);
	SP_RUN(test_fnmatch);
	SP_RUN(make_tree);
	SP_RUN(test_glob_walk);
	SP_RUN(test_read_write);
	SP_RUN(test_tree_ops);
	SP_RUN(test_env_os);
	sp_fs_chdir(old);
	SP_EXPECT(sp_fs_rmtree(dir, false) == 0 && !sp_fs_exists(dir));

	return sp_test_report();
}
