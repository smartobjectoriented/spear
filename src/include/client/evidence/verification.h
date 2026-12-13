/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Grounded, generation-aware verification policy.
 *
 * The policy classifies observed command and tool results. It never consumes
 * assistant claims, and successful inspection commands do not verify changes.
 */

#ifndef EVIDENCE_VERIFICATION_H
#define EVIDENCE_VERIFICATION_H

#include <common/sp.h>

#include <client/task/working_state.h>

struct tool_result_envelope;
struct working_state;

/**
 * @brief What kind of check a command is.
 */

enum verification_category {
	VERIFICATION_CATEGORY_BUILD,
	VERIFICATION_CATEGORY_UNIT_TEST,
	VERIFICATION_CATEGORY_INTEGRATION_TEST,
	VERIFICATION_CATEGORY_LINT,
	VERIFICATION_CATEGORY_STATIC_ANALYSIS,
	VERIFICATION_CATEGORY_EXECUTION,
	VERIFICATION_CATEGORY_TARGETED_INSPECTION,
	VERIFICATION_CATEGORY_GENERAL_INSPECTION,
	VERIFICATION_CATEGORY_UNRELATED,
	VERIFICATION_CATEGORY_UNKNOWN,
};

/**
 * @brief The category's wire value, e.g. "unit_test".
 *
 * @param category  Category to name.
 * @return A static string.
 */

const char *verification_category_str(enum verification_category category);

/**
 * @brief Reads a category from its wire value.
 *
 * @param value     Text to read; NULL matches nothing.
 * @param category  Receives the category when the text names one.
 * @return false when the text names no category, and then *category is untouched.
 */

bool verification_category_parse(const char *value, enum verification_category *category);

/**
 * @brief How much of the change a check covers.
 */

enum verification_coverage {
	VERIFICATION_COVERAGE_FULL,
	VERIFICATION_COVERAGE_PARTIAL,
	VERIFICATION_COVERAGE_NONE,
	VERIFICATION_COVERAGE_UNKNOWN,
};

/**
 * @brief The coverage's wire value, e.g. "partial".
 *
 * @param coverage  Coverage to name.
 * @return A static string.
 */

const char *verification_coverage_str(enum verification_coverage coverage);

/**
 * @brief Reads a coverage from its wire value.
 *
 * @param value     Text to read; NULL matches nothing.
 * @param coverage  Receives the coverage when the text names one.
 * @return false when the text names no coverage, and then *coverage is untouched.
 */

bool verification_coverage_parse(const char *value, enum verification_coverage *coverage);

/**
 * @brief Where the current generation of changes stands when a turn completes.
 */

enum completion_verification_status {
	COMPLETION_VERIFICATION_STATUS_NOT_REQUIRED,
	COMPLETION_VERIFICATION_STATUS_VERIFIED,
	COMPLETION_VERIFICATION_STATUS_PARTIALLY_VERIFIED,
	COMPLETION_VERIFICATION_STATUS_UNVERIFIED,
	COMPLETION_VERIFICATION_STATUS_FAILED,
};

/**
 * @brief The status's wire value, e.g. "partially_verified".
 *
 * @param status  Status to name.
 * @return A static string.
 */

const char *completion_verification_status_str(enum completion_verification_status status);

/**
 * @brief Reads a status from its wire value.
 *
 * @param value   Text to read; NULL matches nothing.
 * @param status  Receives the status when the text names one.
 * @return false when the text names no status, and then *status is untouched.
 */

bool completion_verification_status_parse(const char *value,
					  enum completion_verification_status *status);

/**
 * @brief Gives the categories that never stand as evidence that a change works.
 *
 * An inspection, an unrelated command and a command nothing recognised all
 * observe something, but none of them observes the change: they are
 * recorded, and they never count.
 *
 * @return The shared set of wire values ("general_inspection", "unrelated",
 *         "unknown"), never modified.
 */

const struct sp_set *verification_non_verifying_categories(void);

/**
 * @brief Gives the coverages that say something about the change.
 *
 * @return The shared set of wire values ("full", "partial"), never modified.
 */

const struct sp_set *verification_meaningful_coverage(void);

/**
 * @brief Tells whether a (category, coverage) pair says anything about the change.
 *
 * This is the module-level form, on wire values; it is what a stored
 * verification record carries. verification_evidence_proves_change() asks the
 * same question of an evidence.
 *
 * @param category  Wire value of a category.
 * @param coverage  Wire value of a coverage.
 * @return true when the category verifies and the coverage is full or partial.
 */

bool verification_evidence_proves_change_for(const char *category, const char *coverage);

/**
 * @brief What one observed command or tool result established.
 */

struct verification_evidence {
	const char *verification_id;
	enum verification_category category;
	enum verification_coverage coverage;
	bool executed;			/**< false when the command was refused or never started. */
	enum verification_outcome outcome;
	int64_t mutation_generation;	/**< Generation of changes the result was observed on. */
	const char *action_id;		/**< NULL when no action produced it. */
	const char *command;		/**< NULL when no command was recorded. */
	const char *result_reference;	/**< NULL without a stored result. */
	struct sp_strv *affected_paths;
	bool project_bench;
	const char *summary;		/**< NULL without one. */
};

/**
 * @brief Creates an evidence from its required members.
 *
 * The other members take their defaults: no action, command, result
 * reference or summary, no affected path, not a project bench.
 *
 * @param verification_id      Identifier of the evidence.
 * @param category             What kind of check it was.
 * @param coverage             How much of the change it covered.
 * @param executed             Whether the check actually ran.
 * @param outcome              What it said.
 * @param mutation_generation  Generation of changes it was observed on.
 * @return The evidence.
 */

struct verification_evidence *verification_evidence_new(const char *verification_id,
							enum verification_category category,
							enum verification_coverage coverage,
							bool executed,
							enum verification_outcome outcome,
							int64_t mutation_generation);

/**
 * @brief Tells whether this evidence can stand as verification of the change.
 *
 * An unrecognised command that exits zero exits zero; it does not say the
 * change works. Callers that report an outcome -- a trace event, a counter,
 * a completion gate -- must ask this first.
 *
 * @param self  Evidence to judge.
 * @return true when its category verifies and its coverage is full or partial.
 */

bool verification_evidence_proves_change(const struct verification_evidence *self);

/**
 * @brief The verdict on the current generation of changes.
 */

struct completion_evaluation {
	enum completion_verification_status status;
	int64_t mutation_generation;
	struct sp_vec *evidence;	/**< struct verification_record * the verdict rests on. */
	const char *reason;
};

/**
 * @brief Creates an evaluation.
 *
 * @param status               The verdict.
 * @param mutation_generation  Generation it is about.
 * @param evidence             Records it rests on, struct verification_record *;
 *                             NULL for none.
 * @param reason               Why; NULL reads as "".
 * @return The evaluation.
 */

struct completion_evaluation *completion_evaluation_new(enum completion_verification_status status,
							int64_t mutation_generation,
							struct sp_vec *evidence,
							const char *reason);

/**
 * @brief Tells whether the evaluation is a verified completion.
 *
 * @param self  Evaluation to read.
 * @return true when the status is VERIFIED.
 */

bool completion_evaluation_meaningfully_verified(const struct completion_evaluation *self);

/**
 * @brief The commands a project declares as its own verification.
 */

struct verification_hints {
	struct sp_strv *build_commands;
	struct sp_strv *test_commands;
	struct sp_strv *lint_commands;
	struct sp_strv *acceptance_commands;
};

/**
 * @brief Creates hints that declare nothing.
 *
 * @return The hints, with four empty lists.
 */

struct verification_hints *verification_hints_new(void);

/**
 * @brief Reads the hints out of a project's declaration.
 *
 * Each of "build_commands", "test_commands", "lint_commands" and
 * "acceptance_commands" may be one string or a list; list items are taken as
 * text and the blank ones dropped. Anything else declares nothing.
 *
 * @param raw  The project's dict; NULL declares nothing.
 * @return The hints.
 */

struct verification_hints *verification_hints_from_project(const sp_val *raw);

/**
 * @brief Classifies observed commands and judges a generation of changes.
 */

struct verification_policy {
	struct verification_hints *hints;
};

/**
 * @brief Creates a policy.
 *
 * @param hints  The project's own commands; NULL for none.
 * @return The policy.
 */

struct verification_policy *verification_policy_new(struct verification_hints *hints);

/**
 * @brief Tells what a command verifies, and how much of the change it covers.
 *
 * Project-supplied hints are consulted before the built-in patterns, so a
 * project's own build or test command always wins over a guess. A command
 * sent to the background classifies as unknown: whatever it would have
 * shown, it has not shown it yet.
 *
 * @param self           Policy.
 * @param command        Command line as it was run; NULL reads as "".
 * @param project_bench  The command is the project's bench; false by default.
 * @param changed_paths  Files changed so far; NULL for none. A compiler or an
 *                       interpreter invoked directly is judged against them.
 * @param coverage       Receives the coverage; may be NULL.
 * @return The category.
 */

enum verification_category verification_policy_classify_command(
	const struct verification_policy *self, const char *command, bool project_bench,
	const struct sp_strv *changed_paths, enum verification_coverage *coverage);

/**
 * @brief Builds the evidence of an observed tool result.
 *
 * A command that was refused or never started is recorded as not run rather
 * than as a failure of the code.
 *
 * @param self           Policy.
 * @param envelope       Result of the call.
 * @param arguments      Arguments of the call, a dict; "command" is read.
 * @param state          Working state, for the changed files and the generation.
 * @param project_bench  The call is the project's bench; false by default.
 * @return The evidence; NULL, without an error, when the result proves
 *         nothing: the tool is not a command tool, or an unrecognised command
 *         failed.
 */

struct verification_evidence *verification_policy_evidence_for_tool(
	const struct verification_policy *self, struct tool_result_envelope *envelope,
	const sp_val *arguments, struct working_state *state, bool project_bench);

/**
 * @brief Builds the evidence of a run of the project's bench.
 *
 * Always an integration test of full coverage.
 *
 * @param self              Policy.
 * @param state             Working state, for the generation.
 * @param executed          Whether the bench ran.
 * @param passed            Whether it passed; ignored when it did not run.
 * @param action_id         Action that ran it, or NULL.
 * @param result_reference  Stored result, or NULL.
 * @param summary           What to record; NULL or "" for the standard summary.
 * @return The evidence.
 */

struct verification_evidence *verification_policy_project_bench_evidence(
	const struct verification_policy *self, struct working_state *state, bool executed,
	bool passed, const char *action_id, const char *result_reference, const char *summary);

/**
 * @brief Tells whether the current generation of changes is verified.
 *
 * Only evidence from this generation counts: every mutation invalidates what
 * came before it. A failure stands unless something passed after it, and
 * VERIFIED needs one passing check of full coverage; any number of partial
 * ones do not add up to it.
 *
 * @param self   Policy.
 * @param state  Working state holding the recorded verifications.
 * @return The evaluation.
 */

struct completion_evaluation *verification_policy_evaluate_completion(
	const struct verification_policy *self, struct working_state *state);

#endif
