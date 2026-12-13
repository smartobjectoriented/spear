/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a turn asked about, and where its work is allowed to land.
 *
 * Three boundaries, all read from the operator's own words and the tree,
 * never from what the model found along the way:
 *
 *   a question is not a write      -- see request_intent_advisory()
 *   a named target is not the tree -- request_scope_sibling_write_refusal()
 *   this project is not the disk   -- request_scope_outside_project_refusal()
 *
 * Investigation is not bounded here: reading a sibling target to understand a
 * shared mechanism is how the mechanism is understood. Only writing to a
 * sibling, and searching outside the project, are.
 */

#ifndef TASK_CLASSIFICATION_REQUEST_SCOPE_H
#define TASK_CLASSIFICATION_REQUEST_SCOPE_H

#include <common/sp.h>

/**
 * @brief Default bound of request_scope_discover_build_entrypoints().
 */

#define REQUEST_SCOPE_DISCOVER_LIMIT 12

/**
 * @brief What this turn asked about, in the tree it runs in.
 *
 * Immutable once built: request_scope_of() is the only place that fills one
 * from a request.
 */

struct request_scope {
	const char *root;            /**< Project root, "" when unknown. */
	const char *text;            /**< The operator's words the scope was read from. */
	struct sp_set *anchors;      /**< Case-folded tokens that could name a target. */
	bool broadened;              /**< The operator widened the request to a family. */
	struct sp_strv *extra_roots; /**< Further trees that belong to the project. */
	struct sp_set *referents;    /**< Case-folded names of a project, never of one file. */
	struct sp_set *designated;   /**< Canonical paths the operator asked to change. */
	struct sp_set *prohibited;   /**< Canonical paths the operator said not to touch. */
};

/**
 * @brief Gives the operator's words, without the tool transcript history appends.
 *
 * @param text  A stored user message; NULL reads as "".
 * @return The text up to the transcript marker.
 */

char *request_scope_operator_text(const char *text);

/**
 * @brief Gives the tokens a request could be naming a target with.
 *
 * @param text  The request; NULL reads as "".
 * @return The case-folded tokens longer than one character that are not
 *         stop words.
 */

struct sp_set *request_scope_anchors(const char *text);

/**
 * @brief Tells whether the operator asked for the change on every member of a family.
 *
 * @param text  The request; NULL reads as "".
 * @return true for a quantified family ("all platforms"), "everywhere", or an
 *         explicit grant to change related files.
 */

bool request_scope_broadened(const char *text);

/**
 * @brief Gives the paths the operator wrote out, sorted by what was asked of them.
 *
 * Only a path with a directory counts. A path both asked for and forbidden is
 * forbidden; a path only read, compared or quoted as an example is in
 * neither set. Directories are resolved on disk to name each path once.
 *
 * @param text        The request; NULL reads as "".
 * @param root        Project root the paths are read against.
 * @param writes      Receives the canonical paths to change.
 * @param prohibited  Receives the canonical paths not to touch.
 */

void request_scope_designated_paths(const char *text, const char *root, struct sp_set **writes,
				    struct sp_set **prohibited);

/**
 * @brief Creates an empty scope.
 *
 * @return A scope with "" strings, empty collections and `broadened` false.
 */

struct request_scope *request_scope_new(void);

/**
 * @brief Gives the scope of the current turn.
 *
 * A follow-up that only says "yes, do it" names nothing: what it agrees to
 * was named by the turn before, so that turn's words are read too. Any other
 * turn stands on its own words.
 *
 * @param current      The operator's current request.
 * @param previous     The operator's previous request; NULL or "" for none.
 * @param root         Project root; NULL reads as "".
 * @param extra_roots  Further trees of the project; NULL for none.
 * @param referents    The workspace's name and the declared project ids;
 *                     NULL for none.
 * @return The scope.
 */

struct request_scope *request_scope_of(const char *current, const char *previous, const char *root,
				       const struct sp_strv *extra_roots,
				       const struct sp_strv *referents);

/**
 * @brief Gives every tree the project is made of.
 *
 * @param self  The scope.
 * @return `root` then `extra_roots`, without the empty ones.
 */

struct sp_strv *request_scope_roots(const struct request_scope *self);

/**
 * @brief Says why a write to `target` is outside what the turn asked for.
 *
 * A file whose name is another member of the family an anchor, or a
 * designated path, belongs to is refused, unless the operator widened the
 * request. A shared file passes. The caller lets a refused write through when
 * it states a scope_reason.
 *
 * @param scope   Scope of the turn; NULL refuses nothing.
 * @param target  Path about to be written, absolute or relative to the root.
 * @return The reason, "" when the write is in scope.
 */

const char *request_scope_sibling_write_refusal(const struct request_scope *scope,
						const char *target);

/**
 * @brief Says why `target` is one the operator said not to change.
 *
 * Not lifted by a widened request nor by a scope_reason.
 *
 * @param scope   Scope of the turn; NULL refuses nothing.
 * @param target  Path about to be written.
 * @return The reason, "" when the path was not forbidden.
 */

const char *request_scope_prohibited_write_refusal(const struct request_scope *scope,
						   const char *target);

/**
 * @brief Gives the words that open a compound command.
 *
 * The program of a stage is the word after them ("do", "then", "sudo", ...).
 *
 * @return The shared set, never modified.
 */

const struct sp_set *request_scope_shell_keywords(void);

/**
 * @brief Gives the paths one shell stage writes, as far as its words say.
 *
 * Redirections, the destination of cp/mv/install/ln/rsync, the operands of
 * rm/touch/mkdir/tee and the like, sed -i and dd of=. Devices are left out.
 *
 * @param argv  The words of the stage, program first; never empty.
 * @return The destinations, in the order found.
 */

struct sp_strv *request_scope_shell_destinations(const struct sp_strv *argv);

/**
 * @brief Gives the directory a target list names as a cut scan.
 *
 * A scan that could not list a directory in full names it in the list
 * request_scope_shell_write_targets() returns, by a marker that is not a path.
 *
 * @param target  One item of a target list; may be NULL.
 * @return The directory; NULL when the item is an ordinary path.
 */

const char *request_scope_scan_cut(const char *target);

/**
 * @brief Says why a command whose writes cannot be named is refused.
 *
 * @param target  One item of a target list; may be NULL.
 * @return The reason, "" when the item is an ordinary path.
 */

const char *request_scope_scan_cut_refusal(const char *target);

/**
 * @brief Gives every path a shell command may write.
 *
 * What request_scope_shell_destinations() finds in each stage, plus what cp
 * writes into a directory. An interpreter given its program inline, or a
 * destination only decided at run time (`$f`, find -exec, xargs), counts
 * every path the command names, and for a writer fed by a walk every entry
 * under the directories named. That walk is bounded: a directory it could not
 * finish is in the list as a cut (request_scope_scan_cut()).
 *
 * A relative operand is taken from the directory its stage runs in.
 *
 * @param command  The shell command; NULL or "" gives an empty list.
 * @param scope    Scope of the turn; never NULL.
 * @param cwd      Where the command starts; NULL for the project root.
 * @return The targets, each once, in the order found; NULL with a pending
 *         error.
 * @exception KeyboardInterrupt when SIGINT arrived while a glob was expanded.
 */

struct sp_strv *request_scope_shell_write_targets(const char *command,
						  const struct request_scope *scope,
						  const char *cwd);

/**
 * @brief Gives the files a shell command writes by name.
 *
 * A redirection, tee, truncate, dd of=, the destination of cp, install, ln
 * and rsync, and the files a patch run changes. Scratch files are left out.
 * A destination only decided at run time is "$" in the result.
 *
 * @param command  The shell command; NULL or "" gives an empty list.
 * @param scope    Scope of the turn; never NULL.
 * @param cwd      Where the command starts; NULL for the project root.
 * @return The targets, each once, in the order found.
 */

struct sp_strv *request_scope_shell_overwrite_targets(const char *command,
						      const struct request_scope *scope,
						      const char *cwd);

/**
 * @brief Gives the paths a command removes by name.
 *
 * The operands of rm, rmdir and unlink, and the start points of a find that
 * deletes.
 *
 * @param command  The shell command; NULL or "" gives an empty list.
 * @param scope    Scope of the turn; never NULL.
 * @param cwd      Where the command starts; NULL for the project root.
 * @return The targets, each once, in the order found.
 */

struct sp_strv *request_scope_shell_removal_targets(const char *command,
						    const struct request_scope *scope,
						    const char *cwd);

/**
 * @brief Says why this command writes outside the requested target.
 *
 * The judgement of request_scope_prohibited_write_refusal() and
 * request_scope_sibling_write_refusal(), applied to every path the command
 * writes. A scan that could not be finished refuses the command whatever the
 * scope.
 *
 * @param command  The shell command; NULL or "" refuses nothing.
 * @param scope    Scope of the turn; NULL refuses nothing.
 * @param cwd      Where the command starts; NULL for the project root.
 * @return The reason, "" when the command stays in scope; NULL with a
 *         pending error.
 * @exception KeyboardInterrupt as request_scope_shell_write_targets().
 */

const char *request_scope_shell_write_refusal(const char *command,
					      const struct request_scope *scope, const char *cwd);

/**
 * @brief Says why this command leaves the project it runs in.
 *
 * Refused, unless the operator named the path this turn: a search rooted
 * outside the project, a machine-wide search like locate, and any path in the
 * operator's home directory outside the project. System paths read by name
 * pass.
 *
 * @param command  The shell command; NULL or "" refuses nothing.
 * @param scope    Scope of the turn; NULL refuses nothing.
 * @return The reason, "" when the command stays in the project.
 */

const char *request_scope_outside_project_refusal(const char *command,
						  const struct request_scope *scope);

/**
 * @brief Lists the project-local files that say how this tree is built.
 *
 * Reads only the root and the conventional first-level script directories;
 * never walks, never leaves the root. Order: top-level build files, script
 * entry points, CI, docs.
 *
 * @param root   Project root; NULL or "" reads as ".".
 * @param limit  Most entries returned; REQUEST_SCOPE_DISCOVER_LIMIT by default.
 * @return The paths, relative to the root.
 */

struct sp_strv *request_scope_discover_build_entrypoints(const char *root, int64_t limit);

/**
 * @brief Gives the bounded order to find this project's commands in.
 *
 * @param scope  Scope of the turn; NULL lists no file found.
 * @return The advice, ending with the build entry points found in the root.
 */

const char *request_scope_discovery_hint(const struct request_scope *scope);

/**
 * @brief Says what to do when the command a turn guessed does not exist.
 *
 * Exit 127 is the shell's "no such program" and 126 a script path that is
 * not there; another failure counts only when the output says the program
 * itself was not found.
 *
 * @param command    The shell command that ran.
 * @param output     Its standard output and error; NULL reads as "".
 * @param exit_code  Its exit status as an int value; NULL when it has none.
 * @param scope      Scope of the turn; may be NULL.
 * @return A line naming the missing program followed by
 *         request_scope_discovery_hint(), "" for any other failure.
 */

const char *request_scope_missing_command_hint(const char *command, const char *output,
						const sp_val *exit_code,
						const struct request_scope *scope);

#endif
