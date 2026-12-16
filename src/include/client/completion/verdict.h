/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The evidence plane of a coding turn: canonical log, verdict, final answer.
 *
 * The agent core decides when it has answered; it does not decide whether the
 * answer is true. That is decided here, from what the turn's tools actually
 * did, and it is written into the answer itself: the structured evidence of
 * each call, its compact text for the transcript, the verdict over the whole
 * turn (VERIFIED, UNVERIFIED or NO_CHANGE) and the answer qualified by it.
 */

#ifndef COMPLETION_VERDICT_H
#define COMPLETION_VERDICT_H

#include <common/sp.h>

class Check;
class ProjectCommands;
class ProjectValidationEvidence;
class ToolRecord;
class Verdict;
class VerdictEvidence;
class VerificationPolicy;

/**
 * @brief Names a path the way the evidence reports it.
 *
 * @param ctx   The caller's context.
 * @param path  A path as the tool record carries it.
 * @return The label of that path.
 */

typedef const char *(*verdict_label_fn)(void *ctx, const char *path);

/**
 * @brief Tells whether a changed path is a build's output rather than delivered source.
 *
 * @param ctx   The caller's context.
 * @param path  A changed path, labelled.
 * @return true when the change is a side effect of a build.
 */

typedef bool (*verdict_generated_fn)(void *ctx, const char *path);

/** @brief Status of a harness run of a project command that passed. */

#define VERDICT_PASSED "PASSED"

/** @brief Status of a harness run of a project command that failed. */

#define VERDICT_FAILED "FAILED"

/** @brief Status of a harness run that did not happen, or whose result says nothing. */

#define VERDICT_NOT_RUN "NOT_RUN"

/** @brief Most destinations of one command the harness watches before and after it runs. */

#define VERDICT_WATCHED_TARGETS 64

/**
 * @brief What a coding turn is shown to have done.
 */

class Verdict {
public:
	const char *state;       /**< "VERIFIED", "UNVERIFIED" or "NO_CHANGE". */
	Strv *changed; /**< Source files the turn changed, in first-change order. */
	const char *reason;      /**< Why the turn is unverified; "" otherwise. */

	/**
	 * @brief The tools whose call writes a file: "patch" and "write_file".
	 *
	 * @return The names, in declaration order; never NULL.
	 */

	static const Strv *write_tools();

	/**
	 * @brief Allocates a verdict with an empty state, no changed file and no reason.
	 *
	 * @return The verdict, for the caller to fill.
	 */

	static Verdict *create();

	/**
	 * @brief Reads one tool record as evidence.
	 *
	 * Taken from the record's own fields and metadata, never from a rendering of
	 * it.
	 *
	 * @param record  The record the host was given after the call.
	 * @param label   Names each path; NULL keeps the paths as they are.
	 * @param ctx     Context of label.
	 * @return The evidence; NULL with a pending error on failure.
	 * @exception ValueError when the metadata's "written" entry is not a list of
	 *            (stage, path) pairs.
	 */

	static VerdictEvidence *evidence(const ToolRecord *record,
						 verdict_label_fn label, void *ctx);

	/**
	 * @brief Every file the turn changed, in the order it first changed.
	 *
	 * @param log  The turn's VerdictEvidence, in call order.
	 * @return The files, each once.
	 */

	static Strv *changed_files(const Vec *log);

	/**
	 * @brief Tells whether a path's change is a build's side effect, not a source change.
	 *
	 * Covers the control plane's generated trees and the usual tool caches.
	 *
	 * @param path  A path, relative or absolute.
	 * @return true for a generated path.
	 */

	static bool generated_path(const char *path);

	/**
	 * @brief Names the files a command's stages write, each at the last stage that names it.
	 *
	 * Each path is absolute, resolved from where its stage runs. The last stage
	 * is the cautious one: a write seen after the command is placed after every
	 * check that ran before that stage. A directory change the parse cannot
	 * resolve to where the shell goes leaves the whole observation inconclusive:
	 * one inside a conditional or a loop, one that may fail and still let the
	 * next stage run, and one whose operand walks ".." through a symlink.
	 *
	 * @param command  The shell command.
	 * @param cwd      Directory the command starts in; NULL or "" when unknown.
	 * @return A vector of struct verdict_write_target, possibly empty; NULL, with
	 *         no pending error, when a destination cannot be named or more than
	 *         VERDICT_WATCHED_TARGETS are. NULL with a pending error when a
	 *         symbolic link on the way could not be read.
	 * @exception OSError when a symbolic link cannot be read.
	 */

	static Vec *write_targets(const char *command, const char *cwd);

	/**
	 * @brief Walks the log into its source epochs, its checks and its changed source files.
	 *
	 * A check proves the state the tree was in when it ran, and no later one:
	 * every successful change to delivered source opens a new source epoch. A
	 * refused call changes nothing. A command's own writes move the epoch at the
	 * stage that makes them, so an edit followed by a build in one command is
	 * validated by it, and a build followed by an edit is not.
	 *
	 * @param log        The turn's VerdictEvidence, in call order.
	 * @param generated  Tells build outputs from source; NULL uses Verdict::generated_path().
	 * @param ctx        Context of generated.
	 * @param root       The tree's root, to tell writes inside it; NULL or "" when unknown.
	 * @param epoch      Receives the final source epoch; may be NULL.
	 * @param checks     Receives the Check found, in order; may be NULL.
	 * @param changed    Receives the source files changed, each once; may be NULL.
	 * @return 0.
	 */

	static int timeline(const Vec *log, verdict_generated_fn generated, void *ctx,
			    const char *root, int64_t *epoch, Vec **checks,
			    Strv **changed);

	/**
	 * @brief Lists every verifying command after the last change, and whether it passed.
	 *
	 * @param log     The turn's VerdictEvidence, in call order.
	 * @param policy  Classifies the commands; NULL uses a policy without hints.
	 * @return A vector of struct agent_verification_run, in order: passed means
	 *         not refused, not timed out, and exited 0.
	 */

	static Vec *verification_runs(const Vec *log,
						const VerificationPolicy *policy);

	/**
	 * @brief Writes the compact text of one call for the transcript and the tool log.
	 *
	 * A display ("OK: <path> updated", "(exit N)", "ERROR: ..."): its head is
	 * cut to 200 characters, so nothing is decided from it.
	 *
	 * @param record  The record the host was given after the call.
	 * @param label   Names the changed path shown; NULL keeps it as it is.
	 * @param ctx     Context of label.
	 * @return The entry.
	 */

	static char *canonical_entry(const ToolRecord *record, verdict_label_fn label,
				     void *ctx);

	/**
	 * @brief Reads the harness runs of the project's commands as validation evidence.
	 *
	 * A (command, status, output) run carries no epoch of its own: it is taken to
	 * have run on the tree as it stands, epoch. Its exit status counts only when
	 * nothing filters it: piped into a filter without pipefail, or sent to the
	 * background, a pass says nothing and a failure in its output is still a
	 * failure.
	 *
	 * @param project_runs      The harness's runs, struct agent_verification_project_run *
	 *                          (status "passed", "failed" or "not_run"); NULL
	 *                          reads as no run.
	 * @param project_commands  The project's declared commands; NULL when unknown.
	 * @param epoch             The source epoch the runs are taken to have run on.
	 * @return A vector of ProjectValidationEvidence, in order.
	 */

	static Vec *project_evidence(const Vec *project_runs,
					       const ProjectCommands *project_commands,
					       int64_t epoch);

	/**
	 * @brief Decides the verdict of a turn from its structured evidence alone.
	 *
	 * VERIFIED only when the checks that would show what the answer claims ran
	 * and passed in the final source epoch, after the last change to the
	 * delivered source. A check from before that change proves an earlier tree,
	 * a failed project validation on the final tree is never outweighed, and no
	 * completion stands on a mutation whose effect was not verified. NO_CHANGE
	 * when no source changed.
	 *
	 * @param log   The turn's VerdictEvidence, in call order.
	 * @param opts  Optional arguments; NULL for the defaults.
	 * @return The verdict.
	 */

	static Verdict *decide(const Vec *log,
				      const struct verdict_decide_opts *opts);

	/**
	 * @brief Makes the answer consistent with its verdict.
	 *
	 * An UNVERIFIED answer opens with the verdict, and every sentence that
	 * asserts success unconditionally is marked as not verified where it stands.
	 *
	 * @param answer   The core's final answer.
	 * @param verdict  The verdict decided for the turn.
	 * @return The answer as handed over: answer itself unless the verdict is
	 *         UNVERIFIED.
	 */

	static const char *qualify(const char *answer, const Verdict *verdict);
};

/**
 * @brief One destination a command names as written.
 */

struct verdict_write_target {
	int64_t stage;    /**< Index of the stage that writes it, in command order. */
	const char *path; /**< The destination. */
};

/**
 * @brief One call as the evidence plane reads it.
 */

class VerdictEvidence {
public:
	const char *name;        /**< The tool's name. */
	Strv *changed; /**< Files this call changed, labelled. */
	const char *command;     /**< The terminal command, in full; NULL for another tool. */
	sp_val *exit_code;       /**< The command's exit status; NULL when there is none. */
	bool refused;            /**< The host refused the call before it ran. */
	bool timed_out;          /**< The command did not finish in time. */
	const char *output;      /**< A command's output, its tail. */

	/**
	 * One struct verdict_write_target per destination the harness saw the
	 * command change; NULL when it did not look.
	 */

	Vec *written;

	/**
	 * The effect verdict of a file mutation whose completion this may not
	 * stand for ("partial", "unverified", "failed", "recovery_failed"); ""
	 * otherwise. An observed change stays in the timeline, but
	 * Verdict::decide() never returns VERIFIED over one.
	 */

	const char *failed_effect;

	/**
	 * @brief Allocates an evidence record with the defaults.
	 *
	 * The name is empty, nothing changed, there is no command, no exit status and
	 * no observation of what was written.
	 *
	 * @return The record, for the caller to fill.
	 */

	static VerdictEvidence *create();
};

/**
 * @brief One recognised validation stage, as it ran.
 */

class Check {
public:
	const char *command; /**< The whole command the stage belongs to. */

	/** "build", "clean", "clean+build", "task", "test", "syntax", "check" or "run". */

	const char *kind;
	bool passed;       /**< The stage ran and is shown to have succeeded. */
	int64_t epoch;     /**< The source epoch it ran in. */
	int64_t index;     /**< The call it belongs to, in log order. */
	const char *stage; /**< The stage's own words, when one stage is the check; else "". */

	/**
	 * @brief Allocates a check with empty strings, not passed, epoch and index 0.
	 *
	 * @return The check, for the caller to fill.
	 */

	static Check *create();
};

/**
 * @brief One harness run of a project command, against one source epoch.
 */

class ProjectValidationEvidence {
public:
	const char *status;          /**< VERDICT_PASSED, VERDICT_FAILED or VERDICT_NOT_RUN. */
	const char *validation_kind; /**< "build" or "test". */
	int64_t source_epoch;        /**< The source epoch the command ran on. */
	const char *command;         /**< The command, in full. */
	sp_val *exit_code;           /**< Its exit status; NULL when unknown. */
	const char *evidence;        /**< What the run printed, when it said anything. */
	const char *origin;          /**< "configured" or "probed": where the command came from. */

	/**
	 * @brief Allocates a validation record: empty strings, epoch 0, no exit status.
	 *
	 * @return The record, for the caller to fill.
	 */

	static ProjectValidationEvidence *create();
};

/**
 * @brief Optional arguments of Verdict::decide().
 */

struct verdict_decide_opts {
	/** The harness's runs, struct agent_verification_project_run *; NULL: none. */

	const Vec *project_runs;

	/**
	 * Runs already read as ProjectValidationEvidence *, kept as
	 * they are and taken before project_runs; NULL: none.
	 */

	const Vec *project_evidence;

	const ProjectCommands *project_commands; /**< NULL when unknown. */
	const char *answer;             /**< The core's own final answer; NULL reads as "". */
	verdict_generated_fn generated; /**< NULL uses Verdict::generated_path(). */
	void *generated_ctx;            /**< Context of generated. */
	const char *root;               /**< The tree's root; NULL or "" when unknown. */
};

#endif
