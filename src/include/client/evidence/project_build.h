/* SPDX-License-Identifier: Apache-2.0 */
/*
 * How this tree is built and tested, discovered once and remembered.
 *
 * It is not a per-turn question: a tree is built one way, and the answer
 * belongs to the corpus rather than to the turn that happened to work it out.
 * So it is probed once from the files that are actually there, cached beside
 * the corpus, and handed to the turn and to the verification gate that runs
 * after a write: a change that has not been built is not a change that works.
 *
 * The probes are the ordinary shapes: a CMake tree, a Makefile, cargo, go,
 * npm, a packaged project. A project that wants something else says so in
 * projects.json (`build_commands`, `test_commands`), which wins over every
 * probe.
 */

#ifndef EVIDENCE_PROJECT_BUILD_H
#define EVIDENCE_PROJECT_BUILD_H

#include <common/sp.h>

/**
 * @brief Name of the cache file, kept beside the corpus state and not in the tree.
 */

#define PROJECT_BUILD_CACHE_NAME "build-commands.json"

/**
 * @brief Version of the cache file's layout; a cache of another version is ignored.
 */

#define PROJECT_BUILD_SCHEMA_VERSION 1

/**
 * @brief Default time, in seconds, project_build_run() gives a command.
 */

#define PROJECT_BUILD_RUN_TIMEOUT 900

/**
 * @brief What to run to build this tree, and what to run to test it.
 */

struct project_commands {
	const char *build;  /**< "" when the tree has no build step. */
	const char *test;   /**< "" when the tree has no test command. */
	const char *source; /**< Where the commands come from; "none" by default. */

	/**
	 * Where each command came from, when the two differ: a project may
	 * declare its build and leave its tests to be probed. "" means `source`.
	 */

	const char *build_source;
	const char *test_source;

	/** Paths, relative to the tree, that the declared commands need. */

	struct sp_strv *requires_;
};

/**
 * @brief Creates the commands of a tree that has none.
 *
 * @return Commands with "" strings, source "none" and nothing required.
 */

struct project_commands *project_commands_new(void);

/**
 * @brief Gives the commands a writing turn must survive, in order.
 *
 * @param self  The commands.
 * @return `build` then `test`, without the empty ones.
 */

struct sp_strv *project_commands_verifies(const struct project_commands *self);

/**
 * @brief Gives the required paths absent from the tree.
 *
 * @param self  The commands.
 * @param root  Root of the tree; NULL or "" reads as ".".
 * @return The paths of `requires` that do not exist under `root`.
 */

struct sp_strv *project_commands_missing(const struct project_commands *self, const char *root);

/**
 * @brief Tells whether the project declared how it is verified.
 *
 * What declaring changes is precedence: for a kind the project declared, no
 * probe stands in for its command.
 *
 * @param self  The commands.
 * @return true when `source` is a declared one.
 */

bool project_commands_configured(const struct project_commands *self);

/**
 * @brief Tells where one of this tree's commands comes from.
 *
 * @param self     The commands.
 * @param command  A command; may be NULL.
 * @return "configured" or "probed" for the build or the test command, else "".
 */

const char *project_commands_origin(const struct project_commands *self, const char *command);

/**
 * @brief Gives the commands as written to the cache file.
 *
 * @param self  The commands.
 * @return A dict with "schema_version", "build", "test", "source", then
 *         "build_source" and "test_source" when they are set.
 */

sp_val *project_commands_to_val(const struct project_commands *self);

/**
 * @brief Reads commands back from the cache file's content.
 *
 * @param raw  The parsed content.
 * @return The commands; NULL, with no error, when `raw` is not a dict of the
 *         current schema version.
 */

struct project_commands *project_commands_from_val(const sp_val *raw);

/**
 * @brief Probes the build and test commands this tree actually supports.
 *
 * @param root            Root of the tree.
 * @param infer_unittest  Take a plain `tests` package as a test command;
 *                        false by default, because such a package says where
 *                        the tests live, not how their owner runs them.
 * @return The commands; source "none" when no shape is recognised.
 */

struct project_commands *project_build_probe(const char *root, bool infer_unittest);

/**
 * @brief Gives what projects.json says, which wins over every probe.
 *
 * @param spec  The project's entry; NULL reads as empty.
 * @return The commands, with source "projects.json"; NULL, with no error,
 *         when the entry declares neither a build nor a test command.
 */

struct project_commands *project_build_declared(const sp_val *spec);

/**
 * @brief Options of project_build_commands().
 */

struct project_build_commands_opts {
	const sp_val *spec;    /**< The project's entry in projects.json; NULL for none. */
	const char *cache_dir; /**< Directory of the cache file; NULL or "" for no cache. */
	bool refresh;          /**< Probe again instead of reading the cache. */
	bool infer_unittest;   /**< As for project_build_probe(). */
};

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
						const struct project_build_commands_opts *opts);

/**
 * @brief Gives the last words of a failed command: its errors, or its final lines.
 *
 * @param text  The command's output; NULL reads as "".
 * @return At most six lines and 1200 code points.
 */

char *project_build_summarize(const char *text);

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
		       const char **output);

/**
 * @brief Tells whether a command builds or tests.
 *
 * @param command  The command.
 * @return "tests" or "build".
 */

const char *project_build_kind(const char *command);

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

const char *project_build_new_errors(const char *output, const char *previous, bool *filtered);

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

char *project_build_demand(const char *command, const char *output, const char *previous);

/**
 * @brief Gives what to append when a turn ends with the project still broken.
 *
 * @param command  The command that fails.
 * @param output   Its output; NULL or "" adds no detail line.
 * @return The note, starting with a blank line.
 */

char *project_build_note(const char *command, const char *output);

/**
 * @brief Tells whether a command is one the sandbox can be asked to run at all.
 *
 * @param command  The command.
 * @return true when it splits into at least one shell word.
 */

bool project_build_shlex_ok(const char *command);

#endif
