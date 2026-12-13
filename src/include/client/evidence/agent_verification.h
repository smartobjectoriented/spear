/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a turn changed and what shows that the change works.
 *
 * Read from the tool log and from the project's own build and test commands:
 * the verification runs, the requirement matrix, the notes an answer carries
 * when its change is unverified, and the work-order sections still open.
 */

#ifndef EVIDENCE_AGENT_VERIFICATION_H
#define EVIDENCE_AGENT_VERIFICATION_H

#include <common/sp.h>

struct agent_context;
struct project_commands;
struct work_phase_ledger;

/**
 * @brief One verifying command run after the last change, and what it said.
 */

struct agent_verification_run {
	const char *command;
	bool passed;		/**< Ran, was not refused, and exited zero. */
};

/**
 * @brief One of the project's own build or test commands, as the harness ran it.
 */

struct agent_verification_project_run {
	const char *command;
	const char *status;	/**< "passed", "failed" or "not_run". */
	const char *output;	/**< What went wrong, or "". */
};

/**
 * @brief Lists the files a turn's write tools changed.
 *
 * An entry counts when it starts with the name of a write tool, names a
 * "path" in its arguments and its output starts with "OK".
 *
 * @param tool_log  Tool log of the turn: per call, a head line (the tool's
 *                  name and its JSON arguments) then the output.
 * @return The paths, first occurrences in order.
 */

struct sp_strv *agent_verification_changed_files(const struct sp_strv *tool_log);

/**
 * @brief Gives the categories that establish that a change works.
 *
 * Inspection is not among them: a turn that edited files, listed a directory
 * and stopped had run something after the change and had verified nothing.
 *
 * @return The shared set of category wire values ("build", "unit_test",
 *         "integration_test", "lint", "static_analysis", "execution"), never
 *         modified. Test with verification_category_str().
 */

const struct sp_set *agent_verification_verifying(void);

/**
 * @brief Tells whether the turn changed a file and ran nothing at all after it.
 *
 * Deliberately loose: this drives the mid-turn nudge, and a turn that ran
 * something has at least been pointed at the question. What that something
 * established is settled at the end, by
 * agent_verification_unverified_write_note().
 *
 * @param tool_log  Tool log of the turn.
 * @return true when a write succeeded and no command tool ran after the last one.
 */

bool agent_verification_unverified_change(const struct sp_strv *tool_log);

/**
 * @brief Tells whether every verification the turn ran was a compile of loose files.
 *
 * Such a command is a compiler asked not to produce a program: it links
 * nothing, runs nothing, and says nothing about the program the change was
 * made to.
 *
 * @param runs  The runs, struct agent_verification_run *; NULL for none.
 * @return false for no run, or when one of them is anything else.
 */

bool agent_verification_syntax_only_verification(const struct sp_vec *runs);

/**
 * @brief Gives the turn's status in the requirement ledger's own words.
 *
 * Three readings and no fourth: there is work left, everything reviewed is
 * closed with stated exclusions, or everything reviewed is closed and
 * validated.
 *
 * @param phase  The turn's lifecycle ledger; may be NULL.
 * @return "" when no requirement is carried, else "implementation work
 *         incomplete", "supported profile validated, with exclusions" or
 *         "reviewed requirements satisfied"; NULL with a pending error on
 *         failure.
 */

const char *agent_verification_requirement_status(struct work_phase_ledger *phase);

/**
 * @brief Writes the canonical record: one line per requirement, and one status.
 *
 * Built from the ledger rather than from the answer, and printed whether the
 * news is good or bad. When the answer claims completion over a ledger that
 * says otherwise, the record contradicts it by name.
 *
 * @param phase   The turn's lifecycle ledger; may be NULL.
 * @param answer  The turn's answer, searched for a claim of completion;
 *                NULL reads as "".
 * @return The note, starting with two newlines, or "" when no requirement is
 *         carried; NULL with a pending error on failure.
 */

const char *agent_verification_requirement_matrix_note(struct work_phase_ledger *phase,
						       const char *answer);

/**
 * @brief Lists the files the turn changed.
 *
 * From the agent core's structured evidence when the turn ran there, from
 * the tool log otherwise.
 *
 * @param context   Task the turn belongs to.
 * @param tool_log  Tool log of the turn.
 * @return The paths; NULL with a pending error on failure.
 */

struct sp_strv *agent_verification_turn_changed_files(struct agent_context *context,
						      const struct sp_strv *tool_log);

/**
 * @brief Gives what to append when a turn changed files and never showed they work.
 *
 * The last word on a writing turn is deterministic and comes from the tool
 * log: what changed, whether anything verified it, and what that
 * verification said. It applies on every exit path, the budget's included.
 *
 * @param tool_log          Tool log of the turn.
 * @param project_runs      The harness's own runs of the project's commands,
 *                          struct agent_verification_project_run *; NULL for none.
 * @param project_commands  How the tree builds and tests itself; may be NULL.
 * @return The note, starting with two newlines, or "" when the log names no
 *         changed file or the change stands verified.
 */

const char *agent_verification_unverified_write_note(const struct sp_strv *tool_log,
						     const struct sp_vec *project_runs,
						     struct project_commands *project_commands);

/**
 * @brief The same note, on facts already established.
 *
 * Stays quiet when the harness ran one of the project's commands to a pass
 * or a failure: that outcome is reported elsewhere, in its own words. Order
 * decides otherwise: what stands is the last verification to run.
 *
 * @param changed           Files that changed.
 * @param runs              Verification runs after the last change,
 *                          struct agent_verification_run *; NULL for none.
 * @param project_runs      struct agent_verification_project_run *; NULL for none.
 * @param project_commands  How the tree builds and tests itself; may be NULL.
 * @return The note, starting with two newlines, or "".
 */

const char *agent_verification_write_note(const struct sp_strv *changed,
					  const struct sp_vec *runs,
					  const struct sp_vec *project_runs,
					  struct project_commands *project_commands);

/**
 * @brief Writes the message that sends a turn back to verify its change.
 *
 * @param tool_log  Tool log of the turn.
 * @return The message, naming the changed files or "a file".
 */

char *agent_verification_verify_demand(const struct sp_strv *tool_log);

/**
 * @brief Gives the completion states a turn may still be argued out of.
 *
 * Either nothing covered the change, or what covered it did not pass.
 *
 * @return The shared set of status wire values ("unverified",
 *         "partially_verified", "failed"), never modified. Test with
 *         completion_verification_status_str().
 */

const struct sp_set *agent_verification_needs_verification(void);

/**
 * @brief Records what the project's own build and tests said about this turn.
 *
 * Full coverage, because these are the commands the project declared as its
 * verification. A run that could not be performed is recorded as not run,
 * which is not a pass. Recorded once per generation of changes, and not at
 * all when the commands are not the project's declared ones or the turn has
 * already ended.
 *
 * @param context   Task the runs belong to.
 * @param commands  How the tree builds and tests itself; may be NULL.
 * @param runs      struct agent_verification_project_run *; NULL for none.
 * @return 0, or -1 with a pending error when the state refused a record.
 */

int agent_verification_record_project_verification(struct agent_context *context,
						   struct project_commands *commands,
						   const struct sp_vec *runs);

/**
 * @brief Runs the project's own verification, once per generation of changes.
 *
 * Nothing can have changed between two calls at the same generation, so the
 * first answer is kept on the context until something is written. The
 * commands run in order through the context's confined verifier and stop at
 * the first that does not pass; without a verifier nothing is run and the
 * command is reported "not_run". The lifecycle ledger, when engaged, is told
 * each outcome.
 *
 * @param context   Task whose tree is verified.
 * @param tool_log  Tool log of the turn.
 * @return One struct agent_verification_project_run * per command; empty
 *         when the turn changed nothing, the tree declares no command or
 *         lacks what its build requires; NULL with a pending error on failure.
 */

struct sp_vec *agent_verification_project_build_runs(struct agent_context *context,
						      const struct sp_strv *tool_log);

/**
 * @brief Finds the first of the project's own commands that did not pass.
 *
 * @param context   Task whose tree is verified.
 * @param tool_log  Tool log of the turn.
 * @param command   Receives the command, or "" when all passed.
 * @param output    Receives its output, or "".
 * @return 0, or -1 with a pending error.
 */

int agent_verification_project_build_gap(struct agent_context *context,
					 const struct sp_strv *tool_log, const char **command,
					 const char **output);

/**
 * @brief Tells whether the user asked for the code to change and nothing changed.
 *
 * False as soon as the turn modified something or called a write tool at
 * all. The request is the user's own words, and the evidence is the tool
 * log: neither is a guess about intent.
 *
 * @param question    The user's request; NULL reads as "".
 * @param tool_log    Tool log of the turn.
 * @param did_modify  The turn is already known to have modified a file.
 * @param is_write    The turn's decided answer to "is this a write request",
 *                    a bool; NULL falls back to the request pattern alone.
 * @return true when a change was asked for and none was attempted.
 */

bool agent_verification_asked_to_write_and_did_not(const char *question,
						   const struct sp_strv *tool_log,
						   bool did_modify, const sp_val *is_write);

/**
 * @brief Finds the work order's sections this turn has not finished.
 *
 * An order that supplies acceptance checks is judged by running them through
 * the context's tool executor; each unmet section then carries the "output"
 * its check printed. One that supplies none falls back to the files the turn
 * changed.
 *
 * @param context   Task whose conversation holds the order.
 * @param tool_log  Tool log of the turn.
 * @param cache     The turn's execution cache, a dict handed to the executor.
 * @param order     Receives the order's text, or "" when there is none.
 * @param missing   Receives the unfinished sections, a list of dicts.
 * @return 0, or -1 with a pending error.
 */

int agent_verification_work_order_gap(struct agent_context *context,
				      const struct sp_strv *tool_log, sp_val *cache,
				      const char **order, sp_val **missing);

#endif
