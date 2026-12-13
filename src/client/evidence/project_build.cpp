/* SPDX-License-Identifier: Apache-2.0 */
/*
 * How this tree is built and tested, discovered once and remembered.
 *
 * The answer is probed from the files that are actually there, cached beside
 * the corpus and handed to the turn and to the verification gate that runs
 * after a write. A project that wants something else says so in
 * projects.json (`build_commands`, `test_commands`), which wins over every
 * probe.
 */

#include <client/evidence/project_build.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

/**
 * @brief Tells whether commands from this source count as declared.
 *
 * The project said so in projects.json, or the caller asked for the tests/
 * shape to be inferred and knows what it is asking for.
 *
 * @param source  Where a command came from.
 * @return true for "projects.json" and "unittest".
 */

static bool configured_source(const char *source)
{
	return sp_streq(source, "projects.json") || sp_streq(source, "unittest");
}

/**
 * @brief Creates commands with every field given.
 *
 * @param build   Build command.
 * @param test    Test command.
 * @param source  Where they come from.
 * @return The commands, with no per-kind source and nothing required.
 */

static struct project_commands *make_commands(const char *build, const char *test,
					      const char *source)
{
	struct project_commands *self = project_commands_new();

	self->build = build;
	self->test = test;
	self->source = source;

	return self;
}

/**
 * @brief Creates the commands of a tree that has none.
 *
 * @return Commands with "" strings, source "none" and nothing required.
 */

struct project_commands *project_commands_new(void)
{
	struct project_commands *self = SP_NEW(struct project_commands);

	self->build = "";
	self->test = "";
	self->source = "none";
	self->build_source = "";
	self->test_source = "";
	self->requires_ = sp_strv_new();

	return self;
}

/**
 * @brief Gives the commands a writing turn must survive, in order.
 *
 * @param self  The commands.
 * @return `build` then `test`, without the empty ones.
 */

struct sp_strv *project_commands_verifies(const struct project_commands *self)
{
	struct sp_strv *found = sp_strv_new();

	if (!sp_empty(self->build))
		sp_strv_push(found, self->build);

	if (!sp_empty(self->test))
		sp_strv_push(found, self->test);

	return found;
}

/**
 * @brief Gives the required paths absent from the tree.
 *
 * @param self  The commands.
 * @param root  Root of the tree; NULL or "" reads as ".".
 * @return The paths of `requires` that do not exist under `root`.
 */

struct sp_strv *project_commands_missing(const struct project_commands *self, const char *root)
{
	struct sp_strv *found = sp_strv_new();
	size_t i;

	for (i = 0; self->requires_ && i < self->requires_->len; i++) {
		const char *path = self->requires_->items[i];

		if (!sp_fs_exists(sp_path_join(sp_empty(root) ? "." : root, path, NULL)))
			sp_strv_push(found, path);
	}

	return found;
}

/**
 * @brief Tells whether the project declared how it is verified.
 *
 * What declaring changes is precedence: for a kind the project declared, no
 * probe stands in for its command.
 *
 * @param self  The commands.
 * @return true when `source` is a declared one.
 */

bool project_commands_configured(const struct project_commands *self)
{
	return configured_source(self->source);
}

/**
 * @brief Tells where one of this tree's commands comes from.
 *
 * @param self     The commands.
 * @param command  A command; may be NULL.
 * @return "configured" or "probed" for the build or the test command, else "".
 */

const char *project_commands_origin(const struct project_commands *self, const char *command)
{
	const char *source;

	if (!sp_empty(command) && sp_streq(command, self->build))
		source = sp_empty(self->build_source) ? self->source : self->build_source;
	else if (!sp_empty(command) && sp_streq(command, self->test))
		source = sp_empty(self->test_source) ? self->source : self->test_source;
	else
		return "";

	return configured_source(source) ? "configured" : "probed";
}

/**
 * @brief Gives the commands as written to the cache file.
 *
 * @param self  The commands.
 * @return A dict with "schema_version", "build", "test", "source", then
 *         "build_source" and "test_source" when they are set.
 */

sp_val *project_commands_to_val(const struct project_commands *self)
{
	sp_val *found = spv_dict_of("schema_version", spv_int(PROJECT_BUILD_SCHEMA_VERSION),
				    "build", spv_str(self->build),
				    "test", spv_str(self->test),
				    "source", spv_str(self->source), NULL);

	if (!sp_empty(self->build_source))
		spv_set_str(found, "build_source", self->build_source);

	if (!sp_empty(self->test_source))
		spv_set_str(found, "test_source", self->test_source);

	return found;
}

/**
 * @brief Gives a field of a dict as text, or a default when it is falsy.
 *
 * @param raw   The dict.
 * @param key   The field.
 * @param dflt  The default.
 * @return The text.
 */

static const char *text_or(const sp_val *raw, const char *key, const char *dflt)
{
	sp_val *value = spv_get(raw, key);

	return spv_truthy(value) ? spv_to_str(value) : dflt;
}

/**
 * @brief Reads commands back from the cache file's content.
 *
 * @param raw  The parsed content.
 * @return The commands; NULL, with no error, when `raw` is not a dict of the
 *         current schema version.
 */

struct project_commands *project_commands_from_val(const sp_val *raw)
{
	struct project_commands *found;

	if (!spv_is_dict(raw) ||
	    !spv_eq(spv_get(raw, "schema_version"), spv_int(PROJECT_BUILD_SCHEMA_VERSION)))
		return NULL;

	found = make_commands(text_or(raw, "build", ""), text_or(raw, "test", ""),
			      text_or(raw, "source", "cache"));
	found->build_source = text_or(raw, "build_source", "");
	found->test_source = text_or(raw, "test_source", "");

	return found;
}

/**
 * @brief Gives the CMake option this tree needs before it will configure.
 *
 * A converter with two sides may want a vendor SDK on its target side that a
 * workstation lacks. Read from the file rather than assumed: an option with
 * a "host"-ish value is the one that lets a build machine build.
 *
 * @param root  Root of the tree.
 * @return " -D<NAME>_SIDE=host", or "" when the tree declares no such option.
 */

static const char *cmake_side(const char *root)
{
	char *text = sp_fs_read_text_limit(sp_path_join(root, "CMakeLists.txt", NULL), 40000,
					   SP_DECODE_REPLACE);
	struct sp_match *found;
	const char *name;

	if (!text) {
		sp_err_clear();

		return "";
	}

	found = sp_re_search_p("set\\(\\s*(\\w+_SIDE)\\s+\"?(\\w+)\"?", 0, text);

	if (!found)
		found = sp_re_search_p("if\\(\\s*(\\w+_SIDE)\\s+STREQUAL\\s+\"(\\w+)\"", 0, text);

	if (!found)
		return "";

	name = sp_match_group(found, 1);

	if (!sp_re_search_p(sp_fmt("%s.*host|host.*%s", name, name), SP_RE_I | SP_RE_S, text))
		return "";

	return sp_fmt(" -D%s=host", name);
}

/**
 * @brief Reads the tree's Makefile, trying both usual names.
 *
 * @param root  Root of the tree.
 * @param from  Index of the first name to try: 0 for "Makefile", 1 for "makefile".
 * @param next  Receives the index after the name read.
 * @return The text; NULL when no remaining name can be read.
 */

static char *read_makefile(const char *root, int from, int *next)
{
	static const char *const names[] = { "Makefile", "makefile" };
	int i;

	for (i = from; i < 2; i++) {
		char *text = sp_fs_read_text_ex(sp_path_join(root, names[i], NULL),
						SP_DECODE_REPLACE, false);

		if (text) {
			*next = i + 1;

			return text;
		}

		sp_err_clear();
	}

	*next = 2;

	return NULL;
}

/**
 * @brief Gives `make test` or `make check` if the Makefile declares one.
 *
 * A Makefile is a build, not a promise of tests: probing `make test` on a
 * tree with no such target reported a test failure for a change that had
 * built and been checked.
 *
 * @param root  Root of the tree.
 * @return The command; "" when no such target is declared.
 */

static const char *make_test_target(const char *root)
{
	static const char *const wanted[] = { "test", "check" };
	int from = 0;
	char *text;
	size_t i;

	while ((text = read_makefile(root, from, &from))) {
		struct sp_set *targets = sp_set_from_strv(
			sp_re_findall_p("^([A-Za-z0-9_.-]+)\\s*:(?!=)", SP_RE_M, text));

		for (i = 0; i < SP_ARRAY_LEN(wanted); i++) {
			if (sp_set_has(targets, wanted[i]))
				return sp_cat("make ", wanted[i], NULL);
		}
	}

	return "";
}

/**
 * @brief Gives the target a bare `make` runs: .DEFAULT_GOAL, else the first rule.
 *
 * @param root  Root of the tree.
 * @return The target; "" when there is no Makefile or no rule.
 */

static const char *default_goal(const char *root)
{
	struct sp_match *found;
	int next;
	char *text = read_makefile(root, 0, &next);

	if (!text)
		return "";

	found = sp_re_search_p("^\\.DEFAULT_GOAL\\s*:?=\\s*(\\S+)", SP_RE_M, text);

	if (found)
		return sp_match_group(found, 1);

	found = sp_re_search_p("^([A-Za-z0-9_-][A-Za-z0-9_.-]*)\\s*:(?!=)", SP_RE_M, text);

	return found ? sp_match_group(found, 1) : "";
}

/**
 * @brief Tells whether a file exists in the tree.
 *
 * @param root  Root of the tree.
 * @param name  Path relative to it.
 * @return true when it exists.
 */

static bool here(const char *root, const char *name)
{
	return sp_fs_exists(sp_path_join(root, name, NULL));
}

/**
 * @brief Probes the build and test commands this tree actually supports.
 *
 * @param root            Root of the tree.
 * @param infer_unittest  Take a plain `tests` package as a test command;
 *                        false by default, because such a package says where
 *                        the tests live, not how their owner runs them.
 * @return The commands; source "none" when no shape is recognised.
 */

struct project_commands *project_build_probe(const char *root, bool infer_unittest)
{
	if (here(root, "CMakeLists.txt")) {
		return make_commands(sp_fmt("cmake -S . -B build/harness%s && "
					    "cmake --build build/harness", cmake_side(root)),
				     "ctest --test-dir build/harness --output-on-failure", "cmake");
	}

	/*
	 * A Makefile whose bare `make` only prints its help builds nothing:
	 * offered as the build, it "passed" every change.
	 */

	if ((here(root, "Makefile") || here(root, "makefile")) &&
	    !sp_streq(default_goal(root), "help"))
		return make_commands("make", make_test_target(root), "make");

	if (here(root, "Cargo.toml"))
		return make_commands("cargo build", "cargo test", "cargo");

	if (here(root, "go.mod"))
		return make_commands("go build ./...", "go test ./...", "go");

	if (here(root, "package.json"))
		return make_commands("npm run build --if-present", "npm test", "npm");

	if (here(root, "pyproject.toml") || here(root, "setup.py"))
		return make_commands("", "python -m pytest -q", "python");

	/*
	 * A plain tests package. Last, because a packaged project says how it
	 * is tested and this only says where its tests are. The package marker
	 * is required: without it `unittest discover` collects nothing and
	 * reports "NO TESTS RAN", which reads like a passing run.
	 */

	if (infer_unittest && here(root, sp_path_join("tests", "__init__.py", NULL)))
		return make_commands("", "python3 -m unittest discover -s tests", "unittest");

	return project_commands_new();
}

/**
 * @brief Gives the first command a projects.json field names.
 *
 * @param spec  The project's entry.
 * @param name  The field.
 * @return The string itself, the first item of a non-empty list, else "".
 */

static const char *first_command(const sp_val *spec, const char *name)
{
	sp_val *value = spv_get(spec, name);

	if (spv_is_str(value))
		return spv_as_str(value);

	if (spv_is_list(value) && spv_len(value))
		return spv_to_str(spv_at(value, 0));

	return "";
}

/**
 * @brief Gives what projects.json says, which wins over every probe.
 *
 * @param spec  The project's entry; NULL reads as empty.
 * @return The commands, with source "projects.json"; NULL, with no error,
 *         when the entry declares neither a build nor a test command.
 */

struct project_commands *project_build_declared(const sp_val *spec)
{
	const char *build = first_command(spec, "build_commands");
	const char *test = first_command(spec, "test_commands");
	sp_val *paths = spv_get(spec, "build_requires");
	struct project_commands *found;
	sp_val *path;

	if (sp_empty(build) && sp_empty(test))
		return NULL;

	found = make_commands(build, test, "projects.json");

	if (spv_is_str(paths)) {
		size_t i, n = sp_cplen(spv_as_str(paths));

		/* A string is read character by character, as any sequence is. */

		for (i = 0; i < n; i++)
			sp_strv_push(found->requires_,
				     sp_cpslice(spv_as_str(paths), (int64_t)i, (int64_t)i + 1));

		return found;
	}

	SPV_LIST_FOREACH(paths, path) {
		if (spv_truthy(path))
			sp_strv_push(found->requires_, spv_to_str(path));
	}

	return found;
}

/**
 * @brief Gives the probed commands, cached per project once found.
 *
 * @param root            Root of the tree.
 * @param cache_dir       Directory of the cache file; NULL or "" for none.
 * @param refresh         Probe again instead of reading the cache.
 * @param infer_unittest  As for project_build_probe().
 * @return The commands; NULL with a pending error on an unexpected failure.
 */

static struct project_commands *probed(const char *root, const char *cache_dir, bool refresh,
				       bool infer_unittest)
{
	const char *path = sp_empty(cache_dir) ? "" :
						 sp_path_join(cache_dir, PROJECT_BUILD_CACHE_NAME, NULL);
	struct project_commands *found;

	if (!sp_empty(path) && !refresh) {
		char *text = sp_fs_read_text(path);
		sp_val *raw = text ? sp_json_loads(text) : NULL;

		if (sp_err()) {
			if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
				return NULL;

			sp_err_clear();
		} else {
			found = project_commands_from_val(raw);

			/* Cached before a help-only Makefile was told apart from a build. */

			if (found && !(sp_streq(found->source, "make") &&
				       sp_streq(default_goal(root), "help")))
				return found;
		}
	}

	found = project_build_probe(root, infer_unittest);

	if (!found)
		return NULL;

	if (!sp_empty(path) && !sp_streq(found->source, "none")) {
		char *text = sp_json_dumps_ex(project_commands_to_val(found), SP_JSON_SORT_KEYS, 2);

		if (sp_fs_makedirs(sp_path_dirname(path), 0777, true) < 0 ||
		    sp_fs_write_text(path, text) < 0) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();
		}
	}

	return found;
}

/**
 * @brief Gives this tree's build and test commands: declared, else cached or probed.
 *
 * Each kind on its own: what projects.json declares wins for that kind, and a
 * probe only fills the kind it leaves out. A cache that cannot be read or
 * written is ignored.
 *
 * @param root  Root of the tree.
 * @param opts  Options; NULL for the defaults.
 * @return The commands.
 */

struct project_commands *project_build_commands(const char *root,
						const struct project_build_commands_opts *opts)
{
	static const struct project_build_commands_opts defaults = {};
	struct project_commands *stated, *found, *merged;

	if (!opts)
		opts = &defaults;

	stated = project_build_declared(opts->spec);

	if (stated && !sp_empty(stated->build) && !sp_empty(stated->test))
		return stated;

	found = probed(root, opts->cache_dir, opts->refresh, opts->infer_unittest);

	if (!found)
		return NULL;

	if (!stated)
		return found;

	merged = make_commands(sp_empty(stated->build) ? found->build : stated->build,
			       sp_empty(stated->test) ? found->test : stated->test, stated->source);
	merged->build_source = sp_empty(stated->build) ? found->source : stated->source;
	merged->test_source = sp_empty(stated->test) ? found->source : stated->source;
	merged->requires_ = stated->requires_;

	return merged;
}

/**
 * @brief Gives the last words of a failed command: its errors, or its final lines.
 *
 * @param text  The command's output; NULL reads as "".
 * @return At most six lines and 1200 code points.
 */

char *project_build_summarize(const char *text)
{
	struct sp_strv *all = sp_splitlines(sp_or(text, ""), false);
	struct sp_strv *lines = sp_strv_new();
	struct sp_strv *errors = sp_strv_new();
	size_t i;

	for (i = 0; i < all->len; i++) {
		if (!sp_empty(sp_strip(all->items[i])))
			sp_strv_push(lines, all->items[i]);
	}

	for (i = 0; i < lines->len; i++) {
		if (sp_re_search_p("\\berror\\b|\\bfailed\\b|\\bFAIL\\b", SP_RE_I, lines->items[i]))
			sp_strv_push(errors, lines->items[i]);
	}

	return sp_cpslice(sp_join("\n", sp_strv_slice(errors->len ? errors : lines, -6, SP_END)),
			  0, 1200);
}

/**
 * @brief Runs one verification command on the host.
 *
 * The fallback for callers with no sandbox. Never raises for a command that
 * cannot be started or that times out: that is a failure, with its name as
 * the message.
 *
 * @param command  The shell command; NULL or "" passes without running.
 * @param root     Directory the command runs in.
 * @param timeout  Seconds before it is abandoned; PROJECT_BUILD_RUN_TIMEOUT by default.
 * @param output   Receives what went wrong, "" on success. May be NULL.
 * @return true when the command exited with status 0.
 */

bool project_build_run(const char *command, const char *root, double timeout,
		       const char **output)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *done;

	if (output)
		*output = "";

	if (sp_empty(command))
		return true;

	opts.cwd = root;
	opts.timeout = timeout;
	opts.capture_output = true;
	opts.text = true;
	opts.errors = SP_PROC_ERRORS_REPLACE;
	opts.raise_timeout = true;
	done = sp_proc_run(sp_strv_of("bash", "-lc", command, NULL), &opts);

	if (!done) {
		if (!sp_err_is(&OSError) && !sp_err_is(&SubprocessError))
			return false;

		if (output)
			*output = sp_strdup(sp_err_format());

		sp_err_clear();

		return false;
	}

	if (done->returncode == 0)
		return true;

	if (output)
		*output = project_build_summarize(sp_cat(sp_or(done->out, ""), sp_or(done->err, ""),
							 NULL));

	return false;
}

/**
 * @brief Tells whether a command builds or tests, in the words the reader uses.
 *
 * @param command  The command.
 * @return "tests" or "build".
 */

static const char *kind_of(const char *command)
{
	return sp_re_search_p("\\b(ctest|pytest|test|check)\\b", SP_RE_I, sp_or(command, "")) ?
		       "tests" :
		       "build";
}

/**
 * @brief Tells whether a command builds or tests.
 *
 * @param command  The command.
 * @return "tests" or "build".
 */

const char *project_build_kind(const char *command)
{
	return kind_of(command);
}

/**
 * @brief Gives the failure lines this attempt added, or all of them the first time.
 *
 * What a repair needs is the difference: the lines that were not there before
 * its edit. Nothing is hidden: when the difference is empty the full output
 * is returned, because "nothing new broke" and "nothing is broken" are not
 * the same thing.
 *
 * @param output    Output of this attempt; may be NULL.
 * @param previous  Output of the attempt before; NULL or "" for none.
 * @param filtered  Receives whether the result is only the new lines. May be NULL.
 * @return The new lines, else `output` itself.
 */

const char *project_build_new_errors(const char *output, const char *previous, bool *filtered)
{
	struct sp_strv *before, *lines, *fresh;
	struct sp_set *seen;
	size_t i;

	if (filtered)
		*filtered = false;

	if (sp_empty(previous))
		return output;

	before = sp_splitlines(previous, false);
	seen = sp_set_new();

	for (i = 0; i < before->len; i++) {
		const char *line = sp_strip(before->items[i]);

		if (!sp_empty(line))
			sp_set_add(seen, line);
	}

	lines = sp_splitlines(sp_or(output, ""), false);
	fresh = sp_strv_new();

	for (i = 0; i < lines->len; i++) {
		const char *line = sp_strip(lines->items[i]);

		if (!sp_empty(line) && !sp_set_has(seen, line))
			sp_strv_push(fresh, lines->items[i]);
	}

	if (!fresh->len)
		return output;

	if (filtered)
		*filtered = true;

	return sp_join("\n", fresh);
}

/**
 * @brief Gives what to hand back to a turn whose change does not survive the project.
 *
 * Building and testing are different failures and the message says which.
 *
 * @param command   The command that failed.
 * @param output    Its output.
 * @param previous  Output of the attempt before; "" by default.
 * @return The message.
 */

char *project_build_demand(const char *command, const char *output, const char *previous)
{
	bool filtered;
	const char *shown = project_build_new_errors(output, previous, &filtered);
	const char *detail = sp_empty(shown) ? "" : sp_cat("\n\n", shown, NULL);
	const char *what = sp_streq(kind_of(command), "build") ?
				   "does not compile" :
				   "compiles, but the project's tests no longer pass";
	const char *lead = filtered ? "What your last edit broke that was not broken before:" :
				      sp_fmt("The tree %s. `%s` failed:", what, sp_or(command, ""));

	return sp_cat(lead, detail, "\n\n",
		      "Fix it now, in the code you changed. Read the failure, make the "
		      "smallest edit that answers it, and do not start anything else "
		      "until this command passes. If a test fails for a reason that has "
		      "nothing to do with your change, say which and why -- do not edit "
		      "the test to make it pass.", NULL);
}

/**
 * @brief Gives what to append when a turn ends with the project still broken.
 *
 * @param command  The command that fails.
 * @param output   Its output; NULL or "" adds no detail line.
 * @return The note, starting with a blank line.
 */

char *project_build_note(const char *command, const char *output)
{
	const char *what = sp_streq(kind_of(command), "build") ? "does not build" :
								 "does not pass its own tests";
	char *head = sp_fmt("\n\n\xE2\x9A\xA0 The project %s after this turn: `%s` fails.", what,
			    sp_or(command, ""));
	struct sp_strv *lines;

	if (sp_empty(output))
		return head;

	lines = sp_splitlines(output, false);

	return sp_cat(head, "\n", sp_cpslice(lines->len ? lines->items[0] : "", 0, 200), NULL);
}

/**
 * @brief Tells whether a command is one the sandbox can be asked to run at all.
 *
 * @param command  The command.
 * @return true when it splits into at least one shell word.
 */

bool project_build_shlex_ok(const char *command)
{
	struct sp_strv *parts = sp_shlex_split(command);

	if (!parts) {
		sp_err_clear();

		return false;
	}

	return parts->len > 0;
}
